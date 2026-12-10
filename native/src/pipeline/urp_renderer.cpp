#include <luciora/pipeline/urp_renderer.h>

#include <algorithm>

#include <radray/logger.h>
#include <luciora/pipeline/vanilla_renderer.h>
#include <luciora/scene/world_color.h>

namespace luciora {
namespace {
constexpr auto kSceneFormat = radray::gpu::TextureFormat::RGBA16_FLOAT;

void AddColorTransfer(radray::RDGBuilder& graph, const UrpSceneColor& scene, bool load) {
    const auto source = load ? scene.OutputHandle : scene.Color.Handle;
    const bool dual = !load && scene.DualLayer;
    const auto destination = load ? scene.Color.Handle : scene.OutputHandle;
    const auto& desc = scene.Color.Descriptor;
    const auto format = load ? kSceneFormat : graph.GetTextureDescriptor(scene.OutputHandle)->Format;
    const bool full = scene.Area.Width == desc.Width && scene.Area.Height == desc.Height;
    struct Data {
        const UrpSceneColor* Scene;
        radray::RDGTextureHandle Source;
        radray::gpu::SubresourceRange Range;
        radray::gpu::TextureFormat Format;
        uint32_t Variant;
        radray::RDGBufferHandle Parameters;
        const SrpShaderLibrary::FullscreenPass* Pass{};
        radray::gpu::ShaderParameterSet* Set{};
    };
    radray::RDGBufferHandle parameters;
    if (dual) parameters = FrameConstantBuffer(graph, std::as_bytes(std::span{&scene.Headroom, 1}));
    const auto resolveVariant = dual ? scene.HdrVariant : scene.ResolveVariant;
    const auto variant = load ? scene.LoadVariant : resolveVariant;
    auto raster = graph.AddRasterPass(
                           load ? "UrpLoad" : "UrpResolve",
                           Data{&scene, source, {load ? scene.Output.layer : 0u, 1, load ? scene.Output.mip : 0u, 1, radray::gpu::TextureAspect::Color}, format, variant, parameters},
                           +[](const Data& data, radray::RDGRasterPassContext& ctx) noexcept {
                               auto& encoder = ctx.GetEncoder();
                               const auto& scene = *data.Scene;
                               encoder.SetViewport({0, 0, float(scene.Color.Descriptor.Width), float(scene.Color.Descriptor.Height), 0, 1});
                               encoder.SetScissor(scene.Area);
                               encoder.BindGraphicsPipelineState(data.Pass->Pipeline);
                               encoder.BindShaderParameterSet(data.Pass->SceneColor.GroupSlot, data.Set);
                               encoder.Draw(3, 1, 0, 0);
                               return encoder.IsValid();
                           },
                           +[](Data& data, radray::RDGPrepareContext& ctx) noexcept {
                               const auto& scene = *data.Scene;
                               data.Pass = scene.Library->Fullscreen(*scene.CopyShader, data.Variant, data.Format, data.Parameters.IsValid() ? kSceneFormat : radray::gpu::TextureFormat::UNKNOWN);
                               if (!data.Pass) return false;
                               ctx.Resolve(scene.Color.Handle).SetDebugName("UrpSceneColor");
                               const auto view = ctx.ResolveView(data.Source, {.Dim = radray::gpu::TextureDimension::Dim2DArray,
                                                                               .Range = data.Range,
                                                                               .Usage = radray::gpu::TextureViewUsage::Resource});
                               if (!view) return false;
                               const auto location = data.Pass->SceneColor;
                               radray::InlineVector<radray::TransientParameterBinding, 2> bindings{{location.BindingId, 0, view.Get()}};
                               if (data.Parameters.IsValid()) {
                                   const auto parameter = data.Pass->Bindings.find("DisplayParameters");
                                   if (parameter == data.Pass->Bindings.end()) return false;
                                   bindings.push_back(FrameConstantBinding(parameter->second.Reference.BindingId, ctx.ResolveBuffer(data.Parameters)));
                                   EnsureOrderedBindings(bindings);
                               }
                               auto layout = data.Pass->Layout->GetGroupLayout(location.GroupSlot).Release();
                               data.Set = ctx.GetSlot().AcquireParameterSet(layout, {bindings.data(), bindings.size()}).Get();
                               return data.Set != nullptr;
                           })
                      .ReadTexture(source)
                      .SetRenderArea(scene.Area)
                      .WriteColor(0, destination, (load || full) ? radray::gpu::LoadAction::DontCare : radray::gpu::LoadAction::Load,
                                  radray::gpu::StoreAction::Store, {}, radray::RDGAttachmentSlice{load ? 0u : scene.Output.mip, load ? 0u : scene.Output.layer, 1});
    if (dual) raster.ReadBuffer(parameters, radray::gpu::BufferState::CBuffer)
                  .WriteColor(1, scene.HdrWorld.Handle, radray::gpu::LoadAction::DontCare, radray::gpu::StoreAction::Store);
}
}  // namespace

void UrpSceneColor::BeginGraph(radray::RDGBuilder& graph, FrameTextureImports& imports) {
    const bool continued = Color.Handle.IsValid();
    if (!continued) Color.Handle = graph.CreateTexture(Color.Descriptor);
    if (DualLayer) {
        HdrWorld.Descriptor = Color.Descriptor;
        HdrWorld.Handle = graph.CreateTexture(HdrWorld.Descriptor);
        Ui.Descriptor = Color.Descriptor;
        Ui.Descriptor.Format = radray::gpu::TextureFormat::RGBA8_UNORM;
    }
    const bool full = Area.Width == Color.Descriptor.Width && Area.Height == Color.Descriptor.Height;
    OutputHandle = imports.Import(Output.texture, !Load && full && Output.texture->Desc.MipLevels == 1 && Output.texture->Desc.ArrayLayers == 1);
    if (Load && !continued) AddColorTransfer(graph, *this, true);
}

void UrpSceneColor::EndGraph(radray::RDGBuilder& graph) const {
    AddColorTransfer(graph, *this, false);
    graph.MarkOutput(OutputHandle);
}

UrpRenderer::UrpRenderer(SrpShaderLibrary& library, const SrpMaterialPass& shader, uint32_t copy, uint32_t decode, uint32_t encode, uint32_t dual)
    : _library(library), _shader(shader), _copy(copy), _decode(decode), _encode(encode), _dual(dual) {}

radray::unique_ptr<UrpRenderer> UrpRenderer::Create(SrpShaderLibrary& library, MeshPassResources& mesh) {
    const auto* material = library.Builtin("luciora:urp_scene_color");
    const auto* shader = material ? material->Find("luciora:immediate", 0) : nullptr;
    const auto copy = shader ? shader->FindVariant("TRANSFER=COPY") : std::nullopt;
    const auto decode = shader ? shader->FindVariant("TRANSFER=DECODE") : std::nullopt;
    const auto encode = shader ? shader->FindVariant("TRANSFER=ENCODE") : std::nullopt;
    const auto dual = shader ? shader->FindVariant("TRANSFER=DUAL") : std::nullopt;
    if (!copy || !decode || !encode || !dual) {
        RADRAY_ERR_LOG("Missing default URP SceneColor transfer shader");
        return {};
    }
    for (auto format : {kSceneFormat, radray::gpu::TextureFormat::RGBA8_UNORM}) {
        const auto* pass = library.Fullscreen(*shader, *copy, format);
        if (!pass || pass->Bindings.size() != 1) return {};
        const auto& [name, binding] = *pass->Bindings.begin();
        if (name != "SceneColor" || binding.Kind != radray::gpu::BindingKind::Texture || binding.Count != 1) return {};
    }
    const auto* linearMesh = mesh.LinearWorld();
    if (!linearMesh) return {};
    const auto depth = radray::gpu::TextureFormat::D32_FLOAT;
    const std::span colors{&kSceneFormat, 1};
    for (uint32_t stage = Solid; stage <= Translucent; ++stage) {
        if (!linearMesh->Pipeline(stage, false, false, colors, depth) ||
            (stage <= Cutout && !linearMesh->Pipeline(stage, false, true, colors, depth))) return {};
    }
    if (linearMesh->SupportsWireframe() && (!linearMesh->Pipeline(Solid, true, false, colors, depth) ||
                                            !linearMesh->Pipeline(Solid, true, true, colors, depth))) return {};
    return radray::unique_ptr<UrpRenderer>(new UrpRenderer(library, *shader, *copy, *decode, *encode, *dual));
}

WorldRenderPlan* UrpRenderer::Prepare(const lc_world_frame_desc& frame, const WorldDrawContext& context) const {
    const auto* output = ResolveHandle(context.Owner, frame.color.texture);
    if (!output || !(output->Flags & LC_TEXTURE_ATTACHMENT) || frame.color.mip >= output->Desc.MipLevels ||
        frame.color.layer >= output->Desc.ArrayLayers || radray::gpu::IsDepthStencilFormat(output->Desc.Format)) return nullptr;
    auto& scene = FrameArray<UrpSceneColor>(context.Memory, 1).front();
    scene.Color.Descriptor = {.Dim = radray::gpu::TextureDimension::Dim2D,
                              .Width = std::max(1u, output->Desc.Width >> frame.color.mip),
                              .Height = std::max(1u, output->Desc.Height >> frame.color.mip),
                              .DepthOrArraySize = 1,
                              .MipLevels = 1,
                              .SampleCount = 1,
                              .Format = kSceneFormat,
                              .Usage = radray::gpu::TextureUse::RenderTarget | radray::gpu::TextureUse::Resource};
    scene.Output = frame.color;
    scene.Area = {frame.area.x, frame.area.y, frame.area.width, frame.area.height};
    scene.Load = !(frame.flags & LC_WORLD_CLEAR);
    scene.Library = &_library;
    scene.CopyShader = &_shader;
    const bool mirror = output->Desc.Format == radray::gpu::TextureFormat::RGBA8_UNORM || output->Desc.Format == radray::gpu::TextureFormat::BGRA8_UNORM;
    scene.HdrVariant = _dual;
    scene.LoadVariant = mirror ? _decode : _copy;
    scene.ResolveVariant = mirror ? _encode : _copy;
    auto linearFrame = frame;
    if (frame.view) {
        auto& view = FrameArray<lc_world_state>(context.Memory, 1).front();
        view = *frame.view;
        DecodeWorldRgb(view.clear_color);
        DecodeWorldRgb(view.fog_color);
        DecodeWorldRgb(view.sky_color_flash);
        view.cloud_color = DecodeWorldArgb(view.cloud_color);
        view.border_tint = DecodeWorldArgb(view.border_tint);
        linearFrame.view = &view;
    }
    auto* plan = VanillaRenderer::Build(linearFrame, context, {.Local = &scene.Color});
    if (plan) plan->SceneColor = &scene;
    return plan;
}
}  // namespace luciora
