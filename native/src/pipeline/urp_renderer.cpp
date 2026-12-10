#include <luciora/pipeline/urp_renderer.h>

#include <algorithm>

#include <radray/logger.h>
#include <luciora/pipeline/vanilla_renderer.h>

namespace luciora {
namespace {
constexpr auto kSceneFormat = radray::gpu::TextureFormat::RGBA16_FLOAT;

void AddColorTransfer(radray::RDGBuilder& graph, const UrpSceneColor& scene, bool load) {
    const auto source = load ? scene.OutputHandle : scene.Color.Handle;
    const auto destination = load ? scene.Color.Handle : scene.OutputHandle;
    const auto& desc = scene.Color.Descriptor;
    const auto format = load ? kSceneFormat : scene.Output.texture->Desc.Format;
    const bool full = scene.Area.Width == desc.Width && scene.Area.Height == desc.Height;
    struct Data {
        const UrpSceneColor* Scene;
        radray::RDGTextureHandle Source;
        radray::gpu::SubresourceRange Range;
        radray::gpu::TextureFormat Format;
        const SrpShaderLibrary::FullscreenPass* Pass{};
        radray::gpu::ShaderParameterSet* Set{};
    };
    graph.AddRasterPass(
             load ? "UrpLoad" : "UrpResolve",
             Data{&scene, source, {load ? scene.Output.layer : 0u, 1, load ? scene.Output.mip : 0u, 1, radray::gpu::TextureAspect::Color}, format},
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
                 data.Pass = scene.Library->Fullscreen(*scene.CopyShader, scene.Variant, data.Format);
                 if (!data.Pass) return false;
                 ctx.Resolve(scene.Color.Handle).SetDebugName("UrpSceneColor");
                 const auto view = ctx.ResolveView(data.Source, {.Dim = radray::gpu::TextureDimension::Dim2DArray,
                                                                 .Range = data.Range,
                                                                 .Usage = radray::gpu::TextureViewUsage::Resource});
                 if (!view) return false;
                 const auto location = data.Pass->SceneColor;
                 const radray::TransientParameterBinding binding{location.BindingId, 0, view.Get()};
                 auto layout = data.Pass->Layout->GetGroupLayout(location.GroupSlot).Release();
                 data.Set = ctx.GetSlot().AcquireParameterSet(layout, {&binding, 1}).Get();
                 return data.Set != nullptr;
             })
        .ReadTexture(source)
        .SetRenderArea(scene.Area)
        .WriteColor(0, destination, (load || full) ? radray::gpu::LoadAction::DontCare : radray::gpu::LoadAction::Load,
                    radray::gpu::StoreAction::Store, {}, radray::RDGAttachmentSlice{load ? 0u : scene.Output.mip, load ? 0u : scene.Output.layer, 1});
}
}  // namespace

void UrpSceneColor::BeginGraph(radray::RDGBuilder& graph, FrameTextureImports& imports) {
    Color.Handle = graph.CreateTexture(Color.Descriptor);
    const bool full = Area.Width == Color.Descriptor.Width && Area.Height == Color.Descriptor.Height;
    OutputHandle = imports.Import(Output.texture, !Load && full && Output.texture->Desc.MipLevels == 1 && Output.texture->Desc.ArrayLayers == 1);
    if (Load) AddColorTransfer(graph, *this, true);
}

void UrpSceneColor::EndGraph(radray::RDGBuilder& graph) const {
    AddColorTransfer(graph, *this, false);
    graph.MarkOutput(OutputHandle);
}

UrpRenderer::UrpRenderer(SrpShaderLibrary& library, const SrpMaterialPass& shader, uint32_t variant)
    : _library(library), _shader(shader), _variant(variant) {}

radray::unique_ptr<UrpRenderer> UrpRenderer::Create(SrpShaderLibrary& library, MeshPassResources& mesh) {
    const auto* material = library.Builtin("luciora:urp_scene_color");
    const auto* shader = material ? material->Find("luciora:immediate", 0) : nullptr;
    const auto variant = shader ? shader->FindVariant("Default") : std::nullopt;
    if (!variant) {
        RADRAY_ERR_LOG("Missing default URP SceneColor transfer shader");
        return {};
    }
    for (auto format : {kSceneFormat, radray::gpu::TextureFormat::RGBA8_UNORM}) {
        const auto* pass = library.Fullscreen(*shader, *variant, format);
        if (!pass || pass->Bindings.size() != 1) return {};
        const auto& [name, binding] = *pass->Bindings.begin();
        if (name != "SceneColor" || binding.Kind != radray::gpu::BindingKind::Texture || binding.Count != 1) return {};
    }
    const auto depth = radray::gpu::TextureFormat::D32_FLOAT;
    const std::span colors{&kSceneFormat, 1};
    for (uint32_t stage = Solid; stage <= Translucent; ++stage) {
        if (!mesh.Pipeline(stage, false, false, colors, depth) ||
            (stage <= Cutout && !mesh.Pipeline(stage, false, true, colors, depth))) return {};
    }
    if (mesh.SupportsWireframe() && (!mesh.Pipeline(Solid, true, false, colors, depth) ||
                                     !mesh.Pipeline(Solid, true, true, colors, depth))) return {};
    return radray::unique_ptr<UrpRenderer>(new UrpRenderer(library, *shader, *variant));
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
    scene.Variant = _variant;
    auto* plan = VanillaRenderer::Build(frame, context, {.Local = &scene.Color});
    if (plan) plan->SceneColor = &scene;
    return plan;
}
}  // namespace luciora
