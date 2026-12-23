#include <luciora/world/world_pipeline.h>
#include <luciora/tape/output_pass.h>
#include <luciora/pipeline/kernel_pass.h>
#include <luciora/world/rigid_depth.h>
#include <radray/logger.h>
#include <array>
#include <cstring>

namespace luciora {
namespace {
class LdrWorldPipeline : public WorldPipeline {
public:
    CanvasMode Mode() const noexcept override;
    bool SetupGraph(WorldGraph& graph, const CompiledWorldFrame& frame) const override;
};
class VanillaWorldPipeline final : public LdrWorldPipeline {
public:
    TranslucencyRequirements Translucency() const noexcept override;
};
class ModernWorldPipeline final : public WorldPipeline {
public:
    TranslucencyRequirements Translucency() const noexcept override;
    CanvasMode Mode() const noexcept override;
    bool SetupGraph(WorldGraph& graph, const CompiledWorldFrame& frame) const override;
};

bool PrepareGeometry(WorldGraph& graph, const CompiledWorldFrame& frame) {
    for (auto* layer : frame.Terrain) {
        if (layer && !frame.Scene->SetupGraph(graph.Graph, *layer)) return false;
    }
    return true;
}

radray::RDGTextureHandle Companion(WorldGraph& graph, const luciora_gpu_texture* texture, uint32_t color, bool integer = false) {
    if (texture) return graph.Imports.Import(texture);
    using radray::gpu::TextureFormat;
    using radray::gpu::TextureUse;
    auto handle = graph.Graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = 1, .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = integer ? TextureFormat::R16_UINT : TextureFormat::RGBA8_UNORM, .Usage = TextureUse::Resource | TextureUse::CopyDestination});
    auto upload = radray::RDGTextureUploadSource::Generated(integer ? 2 : 4, color, +[](const uint32_t& value, radray::RDGUploadWriteContext& ctx) noexcept {
        if (ctx.Bytes.size() > sizeof(value)) return false;
        std::memcpy(ctx.Bytes.data(), &value, ctx.Bytes.size());
        return true; });
    graph.Graph.UploadTexture(handle, {0, 0, 0, 0, 1, 1}, std::move(upload));
    return handle;
}

bool BeginCanvas(WorldGraph& graph, const WorldFrameContext& context, radray::RDGTextureHandle mirror, radray::RDGTextureHandle hdr) {
    auto* builtin = graph.Shaders.Builtin("luciora:output");
    const auto* pass = builtin ? builtin->Find("luciora:world_canvas", 0) : nullptr;
    if (!pass) return false;
    const auto target = *graph.Graph.GetTextureDescriptor(hdr);
    using Input = KernelPass::Binding;
    const std::array bindings{
        Input{.Name = "SceneColor", .Texture = mirror},
        Input{.Name = "BlockAtlas", .Texture = graph.Imports.Import(context.Block)},
        Input{.Name = "Lightmap", .Texture = graph.Imports.Import(context.Lightmap)},
        Input{.Name = "NormalAtlas", .Texture = Companion(graph, context.Normal, 0xffff8080u)},
        Input{.Name = "SpecularAtlas", .Texture = Companion(graph, context.Specular, 0x000a00d9u)},
        Input{.Name = "MaterialLut", .Texture = Companion(graph, context.Lut, 0, true)},
        Input{.Name = "Materials", .Buffer = ImportBuffer(*context.Materials, graph.Graph)}};
    auto kernel = KernelPass::Create(graph.Shaders, *pass, 0, bindings);
    const KernelPass::Target output{.Texture = hdr, .Load = radray::gpu::LoadAction::DontCare};
    if (!kernel || !std::move(*kernel).AddFullscreenRaster(graph.Graph, "World.Canvas", {0, 0, target.Width, target.Height}, {&output, 1})) {
        RADRAY_ERR_LOG("World material or atlas binding failed");
        return false;
    }
    return true;
}

TranslucencyRequirements VanillaWorldPipeline::Translucency() const noexcept {
    return {TransparencyModel::VanillaOrdered, true, false};
}

TranslucencyRequirements ModernWorldPipeline::Translucency() const noexcept {
    return {TransparencyModel::VanillaOrdered, true, false};
}

CanvasMode LdrWorldPipeline::Mode() const noexcept {
    return CanvasMode::LdrPassthrough;
}

bool LdrWorldPipeline::SetupGraph(WorldGraph& graph, const CompiledWorldFrame& frame) const {
    return !frame.Canvas.Colors && PrepareGeometry(graph, frame) && graph.Emit(frame.Begin, frame.End);
}

CanvasMode ModernWorldPipeline::Mode() const noexcept {
    return CanvasMode::LinearHdrReactive;
}

bool ModernWorldPipeline::SetupGraph(WorldGraph& graph, const CompiledWorldFrame& frame) const {
    if (!PrepareGeometry(graph, frame)) return false;
    if (frame.Scene && frame.Scene->DepthViews() && !frame.Rigid.empty() && !AddRigidDepth(graph, frame)) return false;
    const auto& canvas = frame.Canvas;
    if (!canvas.Colors) return graph.Emit(frame.Begin, frame.End);
    // Sky and earlier uploads are inputs to the mirror. Resolve before any post-world consumer.
    if (!graph.Emit(frame.Begin, canvas.First)) return false;
    const auto mirror = graph.Imports.Import(canvas.Mirror);
    auto& hdr = canvas.Colors[0];
    auto& reactive = canvas.Colors[1];
    hdr.Handle = graph.Graph.CreateTexture(hdr.Descriptor);
    reactive.Handle = graph.Graph.CreateTexture(reactive.Descriptor);
    graph.Graph.AddClearColor(reactive.Handle, {}, radray::RDGAttachmentSlice{0, 0, 1});
    const bool ready = frame.Scene ? BeginCanvas(graph, frame.Scene->Context(), mirror, hdr.Handle)
                                   : OutputPassResources::TransferCanvas(graph.Graph, graph.Shaders, mirror, hdr.Handle, false);
    if (!ready ||
        !graph.Emit(canvas.First, frame.End) ||
        !OutputPassResources::TransferCanvas(graph.Graph, graph.Shaders, hdr.Handle, mirror, true)) return false;
    graph.Graph.MarkOutput(mirror);
    graph.Display = hdr.Handle;
    return true;
}
}  // namespace

TranslucencyRequirements WorldPipeline::Translucency() const noexcept {
    return {};
}

const WorldPipeline* WorldPipeline::Find(std::string_view id) noexcept {
    static const LdrWorldPipeline passthrough;
    static const VanillaWorldPipeline vanilla;
    static const ModernWorldPipeline modern;
    if (id == "luciora:passthrough") return &passthrough;
    if (id == "luciora:vanilla") return &vanilla;
    if (id == "luciora:modern") return &modern;
    return nullptr;
}

bool WorldPipeline::Configure(std::string_view json) const noexcept {
    return json == "{}";
}
}  // namespace luciora
