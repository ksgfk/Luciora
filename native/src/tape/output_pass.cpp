#include <luciora/tape/output_pass.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <utility>

#include <radray/logger.h>
#include <radray/inline_vector.h>
#include <luciora/graph/frame_upload.h>
#include <luciora/shader/srp_shader_library.h>

namespace luciora {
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
enum class DisplayEncoding : uint32_t { Sdr,
                                        ScRgb,
                                        Hdr10 };

struct DisplayTransfer {
    bool LinearSource{};
    DisplayEncoding Encoding{};
    float PaperScale{1}, UiScale{1};
    radray::RDGTextureHandle Ui;
};

const SrpShaderLibrary::FullscreenPass& ResolveOutput(SrpShaderLibrary& library, const SrpMaterialPass& pass, radray::gpu::TextureFormat format) {
    const auto variant = pass.FindVariant("Default");
    const auto* cached = variant ? library.Fullscreen(pass, *variant, format) : nullptr;
    if (!cached || !cached->OutputGroup) RADRAY_ABORT("Invalid fullscreen output pipeline");
    return *cached;
}

void DrawOutput(radray::RDGBuilder& graph, const SrpShaderLibrary::FullscreenPass& pass,
                radray::RDGTextureHandle source, radray::RDGTextureHandle destination, uint32_t width, uint32_t height,
                uint32_t sourceMip, bool flip, bool sizes, DisplayTransfer transfer = {}, bool preserve = false) {
    const auto target = *graph.GetTextureDescriptor(destination);
    const radray::array<uint32_t, 12> words{flip ? target.Height : 0, uint32_t(transfer.LinearSource), uint32_t(transfer.Encoding), std::bit_cast<uint32_t>(transfer.PaperScale),
                                            sizes ? width : 0, sizes ? height : 0, sizes ? target.Width : 0, sizes ? target.Height : 0, std::bit_cast<uint32_t>(transfer.UiScale)};
    const auto alignment = pass.UniformAlignment;
    const auto bytes = std::max<uint64_t>(sizeof(words), pass.OutputBytes);
    const auto size = bytes + (alignment - bytes % alignment) % alignment;
    const auto constants = graph.CreateDynamicBuffer(
        {.MaxSize = size, .Usage = radray::gpu::BufferUse::CBuffer},
        radray::RDGUploadSource::Generated(
            size,
            words,
            +[](const radray::array<uint32_t, 12>& constants, radray::RDGUploadWriteContext& ctx) noexcept {
                std::fill(ctx.Bytes.begin() + sizeof(constants), ctx.Bytes.end(), radray::byte{});
                std::memcpy(ctx.Bytes.data(), constants.data(), sizeof(constants));
                return true;
            }));
    struct Data {
        radray::RDGTextureHandle Source;
        radray::RDGTextureHandle Ui;
        uint32_t Width;
        uint32_t Height;
        uint32_t Mip;
        radray::RDGBufferHandle Constants;
        const SrpShaderLibrary::FullscreenPass* Pass;
        radray::gpu::GraphicsPipelineState* Pipeline{};
        uint32_t Group{};
        radray::gpu::ShaderParameterSet* Parameters{};
    };
    auto raster = graph.AddRasterPass(
        "Luciora Output",
        Data{source, transfer.Ui, target.Width, target.Height, sourceMip, constants, &pass},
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
            radray::InlineVector<radray::TransientParameterBinding, 3> bindings{
                {sceneId, 0, view.Get()},
                FrameConstantBinding(parametersId, context.ResolveBuffer(data.Constants)),
            };
            if (data.Ui.IsValid()) {
                const auto ui = context.ResolveView(data.Ui, {.Dim = radray::gpu::TextureDimension::Dim2D,
                                                              .Range = {0, 1, 0, 1, radray::gpu::TextureAspect::Color},
                                                              .Usage = radray::gpu::TextureViewUsage::Resource});
                if (!ui) return false;
                const auto layer = cached.Bindings.find("UiLayer");
                if (layer == cached.Bindings.end()) return false;
                bindings.push_back({layer->second.Reference.BindingId, 0, ui.Get()});
            }
            EnsureOrderedBindings({bindings.data(), bindings.size()});
            data.Parameters = context.GetSlot().AcquireParameterSet(cached.OutputGroup, bindings).Get();
            return data.Parameters != nullptr;
        });
    if (transfer.Ui.IsValid()) raster.ReadTexture(transfer.Ui);
    raster.ReadBuffer(constants, radray::gpu::BufferState::CBuffer)
        .ReadTexture(source)
        .WriteColor(0, destination, preserve ? radray::gpu::LoadAction::Load : radray::gpu::LoadAction::DontCare, radray::gpu::StoreAction::Store);
}
}  // namespace

void OutputPassResources::AddCrosshair(radray::RDGBuilder& graph, SrpShaderLibrary& shaders, radray::RDGTextureHandle mirror,
                                       radray::RDGTextureHandle mask, radray::RDGTextureHandle ui) {
    const auto target = *graph.GetTextureDescriptor(ui);
    const auto* shader = shaders.Builtin("luciora:output")->Find("luciora:hdr_crosshair", 0);
    if (!shader) RADRAY_ABORT("Missing HDR crosshair shader");
    DrawOutput(graph, ResolveOutput(shaders, *shader, target.Format), mirror, ui, target.Width, target.Height, 0, false, true, {.Ui = mask}, true);
}

void OutputPassResources::AddPass(
    radray::RDGBuilder& graph,
    SrpShaderLibrary& shaders,
    radray::RDGTextureHandle source,
    radray::RDGTextureHandle destination,
    uint32_t width,
    uint32_t height,
    uint32_t sourceMip,
    bool flip, radray::gpu::SwapChainFormat format, HdrPresentationParams params,
    radray::RDGTextureHandle world, radray::RDGTextureHandle ui) {
    const auto* builtin = shaders.Builtin("luciora:output");
    const auto* fallback = builtin ? builtin->Find("luciora:immediate", 0) : nullptr;
    const auto* pass = shaders.Find("luciora:output", "luciora:immediate");
    if (!pass) pass = fallback;
    if (!fallback) RADRAY_ABORT("Missing built-in output shader");
    const auto target = *graph.GetTextureDescriptor(destination);
    using radray::gpu::TextureFormat;
    using radray::gpu::SwapChainFormat;
    const bool layered = world.IsValid() && format != SwapChainFormat::BT709_G22_8BIT;
    auto encoding = DisplayEncoding::Sdr;
    if (format == SwapChainFormat::BT709_G10_16BIT) encoding = DisplayEncoding::ScRgb;
    if (format == SwapChainFormat::BT2020_G2084_10BIT) encoding = DisplayEncoding::Hdr10;
    DisplayTransfer transfer{.LinearSource = layered,
                             .Encoding = encoding,
                             .PaperScale = layered ? params.PaperWhiteScale : params.UiWhiteScale,
                             .UiScale = params.UiWhiteScale,
                             .Ui = layered ? ui : radray::RDGTextureHandle{}};
    const auto* composite = transfer.Ui.IsValid() ? builtin->Find("luciora:hdr_layers", 0) : fallback;
    if (!composite) RADRAY_ABORT("Missing built-in HDR composition pass");
    if (layered) {
        source = world;
        sourceMip = 0;
    }
    if (pass != fallback) {
        const bool needsConversion = transfer.Encoding != DisplayEncoding::Sdr;
        const auto intermediateFormat = needsConversion ? TextureFormat::RGBA16_FLOAT : target.Format;
        if (layered) {
            // Supply the custom pack with display-encoded values, including highlights above one.
            auto composed = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = width, .Height = height, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = intermediateFormat, .Usage = radray::gpu::TextureUse::RenderTarget | radray::gpu::TextureUse::Resource});
            auto pre = transfer;
            pre.Encoding = DisplayEncoding::Sdr;
            pre.UiScale /= pre.PaperScale;
            pre.PaperScale = 1;
            DrawOutput(graph, ResolveOutput(shaders, *composite, intermediateFormat), source, composed, width, height, 0, false, true, pre);
            source = composed;
            transfer.LinearSource = false;
            transfer.Ui = {};
            composite = fallback;
        }
        const auto& custom = ResolveOutput(shaders, *pass, intermediateFormat);
        if (!needsConversion && (custom.OutputSizes || (width == target.Width && height == target.Height))) {
            DrawOutput(graph, custom, source, destination, width, height, sourceMip, flip, custom.OutputSizes);
            return;
        }
        // Legacy packs operate on scene values. Apply display encoding once, after their pass.
        const auto outWidth = custom.OutputSizes ? target.Width : width;
        const auto outHeight = custom.OutputSizes ? target.Height : height;
        auto intermediate = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = outWidth, .Height = outHeight, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = intermediateFormat, .Usage = radray::gpu::TextureUse::RenderTarget | radray::gpu::TextureUse::Resource});
        DrawOutput(graph, custom, source, intermediate, width, height, sourceMip, flip, custom.OutputSizes);
        width = outWidth;
        height = outHeight;
        source = intermediate;
        sourceMip = 0;
        flip = false;
    }
    const auto& output = ResolveOutput(shaders, *composite, target.Format);
    DrawOutput(graph, output, source, destination, width, height, sourceMip, flip, true, transfer);
}
}  // namespace luciora
