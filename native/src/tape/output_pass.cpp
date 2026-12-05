#include <raynium/tape/output_pass.h>

#include <algorithm>
#include <cstring>
#include <utility>

#include <radray/logger.h>
#include <raynium/graph/frame_upload.h>
#include <raynium/shader/srp_shader_library.h>

namespace raynium {
bool OutputPassResources::Accepts(const radray::shader::ShaderFamilyLayoutDesc& family, bool requireScaling) {
    const auto variant = std::find_if(family.Variants.begin(), family.Variants.end(), [](const auto& v) { return v.Name == "Default"; });
    if (variant == family.Variants.end() || !variant->DXIL || !variant->SPIRV) return false;
    const auto& layout = family.SharedLayout;
    std::optional<radray::shader::ShaderBindingReference> scene, parameters;
    for (const auto& group : layout.Groups) {
        for (const auto& entry : group.Bindings) {
            const auto& binding = entry.Binding;
            if (binding.Count != 1) continue;
            const radray::shader::ShaderBindingReference ref{group.GroupSlot, binding.BindingId};
            if (entry.Name == "SceneColor" && binding.Kind == radray::gpu::BindingKind::Texture) scene = ref;
            if (entry.Name == "OutputParameters" && binding.Kind == radray::gpu::BindingKind::CBuffer &&
                entry.BufferByteSize >= 16 && entry.BufferByteSize <= 256 && entry.TypeIndex) {
                if (requireScaling && (entry.BufferByteSize < 32 || !SrpShaderLibrary::HasOutputSizes(family, *entry.TypeIndex))) return false;
                auto field = radray::shader::FindShaderTypeMember(layout.Types, *entry.TypeIndex, "OutputRegion");
                if (field && field->AbsoluteOffset == 0 && field->Size == 16 &&
                    field->Kind == radray::shader::ShaderTypeKind::Vector && field->ScalarKind == radray::shader::ShaderScalarKind::SignedInteger)
                    parameters = ref;
            }
        }
    }
    if (!scene || !parameters || scene->GroupSlot != parameters->GroupSlot) return false;
    for (auto* iface : {&*variant->DXIL, &*variant->SPIRV}) {
        const auto& bindings = iface->ActiveBindings;
        if (iface->Stages != radray::gpu::ShaderStage::Graphics || !iface->VertexInputs.empty() || !iface->ActivePushConstants.empty() ||
            bindings.size() != 2 || std::find(bindings.begin(), bindings.end(), *scene) == bindings.end() ||
            std::find(bindings.begin(), bindings.end(), *parameters) == bindings.end()) return false;
    }
    return true;
}

namespace {
const SrpShaderLibrary::FullscreenPass& ResolveOutput(SrpShaderLibrary& library, const SrpMaterialPass& pass, radray::gpu::TextureFormat format) {
    const auto variant = pass.FindVariant("Default");
    const auto* cached = variant ? library.Fullscreen(pass, *variant, format) : nullptr;
    if (!cached || !cached->OutputGroup) RADRAY_ABORT("Invalid fullscreen output pipeline");
    return *cached;
}

void DrawOutput(radray::RDGBuilder& graph, const SrpShaderLibrary::FullscreenPass& pass,
                radray::RDGTextureHandle source, radray::RDGTextureHandle destination, uint32_t width, uint32_t height,
                uint32_t sourceMip, bool flip, bool sizes) {
    const auto target = *graph.GetTextureDescriptor(destination);
    const radray::array<uint32_t, 8> words{flip ? target.Height : 0, 0, 0, 0,
                                           sizes ? width : 0, sizes ? height : 0, sizes ? target.Width : 0, sizes ? target.Height : 0};
    const auto alignment = pass.UniformAlignment;
    const auto bytes = std::max<uint64_t>(sizeof(words), pass.OutputBytes);
    const auto size = bytes + (alignment - bytes % alignment) % alignment;
    const auto constants = graph.CreateDynamicBuffer(
        {.MaxSize = size, .Usage = radray::gpu::BufferUse::CBuffer},
        radray::RDGUploadSource::Generated(
            size,
            words,
            +[](const radray::array<uint32_t, 8>& constants, radray::RDGUploadWriteContext& ctx) noexcept {
                std::fill(ctx.Bytes.begin() + sizeof(constants), ctx.Bytes.end(), radray::byte{});
                std::memcpy(ctx.Bytes.data(), constants.data(), sizeof(constants));
                return true;
            }));
    struct Data {
        radray::RDGTextureHandle Source;
        uint32_t Width;
        uint32_t Height;
        uint32_t Mip;
        radray::RDGBufferHandle Constants;
        const SrpShaderLibrary::FullscreenPass* Pass;
        radray::gpu::GraphicsPipelineState* Pipeline{};
        uint32_t Group{};
        radray::gpu::ShaderParameterSet* Parameters{};
    };
    graph.AddRasterPass(
             "Raynium Output",
             Data{source, target.Width, target.Height, sourceMip, constants, &pass},
             +[](const Data& data, radray::RDGRasterPassContext& context) noexcept {
                 auto& encoder = context.GetEncoder();
                 encoder.SetViewport({0, 0, float(data.Width), float(data.Height), 0, 1});
                 encoder.SetScissor({0, 0, data.Width, data.Height});
                 encoder.BindGraphicsPipelineState(data.Pipeline);
                 encoder.BindShaderParameterSet(data.Group, data.Parameters);
                 encoder.Draw(3, 1, 0, 0);
                 return encoder.IsValid();
             },
             +[](Data& data, radray::RDGPrepareContext& context) noexcept {
                 auto view = context.ResolveView(data.Source, {
                                                                  .Dim = radray::gpu::TextureDimension::Dim2D,
                                                                  .Range = {0, 1, data.Mip, 1, radray::gpu::TextureAspect::Color},
                                                                  .Usage = radray::gpu::TextureViewUsage::Resource,
                                                              });
                 if (!view) return false;
                 const auto& cached = *data.Pass;
                 const auto scene = cached.SceneColor;
                 const auto parameters = cached.OutputParameters;
                 const auto sceneId = scene.BindingId;
                 const auto parametersId = parameters.BindingId;
                 data.Group = scene.GroupSlot;
                 data.Pipeline = cached.Pipeline;
                 const radray::TransientParameterBinding bindings[]{
                     {sceneId, 0, view.Get()},
                     FrameConstantBinding(parametersId, context.ResolveBuffer(data.Constants)),
                 };
                 data.Parameters = context.GetSlot().AcquireParameterSet(cached.OutputGroup, bindings).Get();
                 return data.Parameters != nullptr;
             })
        .ReadBuffer(constants, radray::gpu::BufferState::CBuffer)
        .ReadTexture(source)
        .WriteColor(0, destination, radray::gpu::LoadAction::DontCare, radray::gpu::StoreAction::Store);
}
}  // namespace

void OutputPassResources::AddPass(
    radray::RDGBuilder& graph,
    SrpShaderLibrary& shaders,
    radray::RDGTextureHandle source,
    radray::RDGTextureHandle destination,
    uint32_t width,
    uint32_t height,
    uint32_t sourceMip,
    bool flip) {
    const auto* builtin = shaders.Builtin("raynium:output");
    const auto* fallback = builtin ? builtin->Find("raynium:immediate", 0) : nullptr;
    const auto* pass = shaders.Find("raynium:output", "raynium:immediate");
    if (!pass) pass = fallback;
    if (!pass) RADRAY_ABORT("Missing output shader");
    const auto target = *graph.GetTextureDescriptor(destination);
    const auto& cached = ResolveOutput(shaders, *pass, target.Format);
    const bool sizes = cached.OutputSizes;
    if (!sizes && (width != target.Width || height != target.Height)) {
        const auto& scaler = ResolveOutput(shaders, *fallback, target.Format);
        if (!scaler.OutputSizes) RADRAY_ABORT("Cannot load the built-in output scaler");
        auto intermediate = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = width, .Height = height, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = target.Format, .Usage = radray::gpu::TextureUse::RenderTarget | radray::gpu::TextureUse::Resource});
        DrawOutput(graph, cached, source, intermediate, width, height, sourceMip, flip, false);
        DrawOutput(graph, scaler, intermediate, destination, width, height, 0, false, true);
        return;
    }
    DrawOutput(graph, cached, source, destination, width, height, sourceMip, flip, sizes);
}
}  // namespace raynium
