#include <luciora/world/modern_world_pipeline.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string_view>

#include <radray/logger.h>
#include <yyjson.h>

#include <luciora/graph/frame_upload.h>
#include <luciora/pipeline/immediate_draw.h>
#include <luciora/pipeline/kernel_pass.h>
#include <luciora/pipeline/raster_records.h>
#include <luciora/shader/modern_pipeline_shaders.h>
#include <luciora/tape/output_pass.h>
#include <luciora/world/rigid_depth.h>

namespace luciora {
namespace {
constexpr std::array<radray::gpu::TextureFormat, 2> kHdrTargetFormats{
    radray::gpu::TextureFormat::RGBA16_FLOAT,
    radray::gpu::TextureFormat::R8_UNORM};

std::string_view JsonText(yyjson_val* value) noexcept {
    return yyjson_is_str(value) ? std::string_view{yyjson_get_str(value), yyjson_get_len(value)} : std::string_view{};
}

template <class Enum>
bool ParseChoice(yyjson_val* value, std::initializer_list<std::string_view> names, Enum& out) noexcept {
    if (!yyjson_is_str(value)) return false;
    const auto text = JsonText(value);
    size_t index = 0;
    for (auto candidate : names) {
        if (text == candidate) {
            out = static_cast<Enum>(index);
            return true;
        }
        ++index;
    }
    return false;
}

radray::RDGTextureHandle Companion(WorldGraph& graph, const luciora_gpu_texture* texture, uint32_t color, bool integer = false) {
    if (texture) return graph.Imports.Import(texture);
    using radray::gpu::TextureFormat;
    using radray::gpu::TextureUse;
    auto handle = graph.Graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D,
                                             .Width = 1,
                                             .Height = 1,
                                             .DepthOrArraySize = 1,
                                             .MipLevels = 1,
                                             .SampleCount = 1,
                                             .Format = integer ? TextureFormat::R16_UINT : TextureFormat::RGBA8_UNORM,
                                             .Usage = TextureUse::Resource | TextureUse::CopyDestination});
    auto upload = radray::RDGTextureUploadSource::Generated(
        integer ? 2 : 4, color, +[](const uint32_t& value, radray::RDGUploadWriteContext& ctx) noexcept {
            if (ctx.Bytes.size() > sizeof(value)) return false;
            std::memcpy(ctx.Bytes.data(), &value, ctx.Bytes.size());
            return true;
        });
    graph.Graph.UploadTexture(handle, {0, 0, 0, 0, 1, 1}, std::move(upload));
    return handle;
}

radray::RDGBufferHandle FallbackMaterials(WorldGraph& graph) {
    static constexpr std::array<radray::byte, 64> kZero{};
    return graph.Graph.CreateDynamicBuffer(
        {.MaxSize = kZero.size(), .Usage = radray::gpu::BufferUse::Resource},
        radray::RDGUploadSource::BorrowedBytes(kZero));
}

bool DecodeCanvas(WorldGraph& graph, const WorldFrameContext& context, radray::RDGTextureHandle mirror, radray::RDGTextureHandle hdr) {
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

bool IsTranslucentBoundary(const WorldNode& node) noexcept {
    if (node.Terrain && node.Terrain->IsTranslucent()) return true;
    return node.AlphaMode == 2 || node.Semantic == SemanticKind::Particle;
}

struct NodeRef {
    ManagedTerrain* Terrain{};
    ImmediateDraw* Draw{};
    bool HasViewport{};
    radray::Rect Viewport{};
    uint32_t TimestampIndex{UINT32_MAX};
};

radray::Rect AddGeometryPass(
    WorldGraph& graph,
    std::string_view name,
    std::span<const NodeRef> nodes,
    radray::RDGTextureHandle hdrColor,
    radray::RDGTextureHandle reactive,
    radray::RDGTextureHandle mainDepth,
    radray::Rect area,
    radray::Rect initialViewport,
    bool clearDepth,
    float depthClear) {
    const auto depthDesc = *graph.Graph.GetTextureDescriptor(mainDepth);
    const auto depthAspects = radray::gpu::GetTextureFormatAspects(depthDesc.Format);
    const RasterPassTargets targets{kHdrTargetFormats, area.Width, area.Height, nullptr};
    bool hasTimestamp = false;
    radray::Rect finalViewport = initialViewport;
    for (const auto& node : nodes) {
        if (node.Terrain) {
            node.Terrain->Import(graph.Graph, graph.Imports);
        } else if (node.Draw) {
            node.Draw->Import(graph.Graph, graph.Imports, graph.Instances);
        } else if (node.TimestampIndex != UINT32_MAX) {
            hasTimestamp = true;
        } else if (node.HasViewport) {
            finalViewport = {node.Viewport.X, node.Viewport.Y,
                             node.Viewport.Width ? node.Viewport.Width : area.Width,
                             node.Viewport.Height ? node.Viewport.Height : area.Height};
        }
    }
    auto& memory = graph.Imports.Slot().GetMemoryResource();
    const auto copied = FrameArray<NodeRef>(memory, nodes.size());
    std::copy(nodes.begin(), nodes.end(), copied.begin());
    const auto prepared = FrameArray<PreparedTerrainDraw>(memory, nodes.size());
    struct PassData {
        std::span<const NodeRef> Nodes;
        std::span<PreparedTerrainDraw> Prepared;
        RasterPassTargets Targets;
        radray::Rect Area;
        radray::Rect InitialViewport;
        radray::gpu::TextureFormat DepthFormat;
        const FrameTimestamps* Timestamps;
        std::string_view Name;
    };
    auto pass = graph.Graph.AddRasterPass(
        name,
        PassData{copied, prepared, targets, area, initialViewport, depthDesc.Format, graph.Timestamps, name},
        +[](radray::RDGRasterPassBuilder& builder, PassData& data) {
            for (const auto& node : data.Nodes) {
                if (node.Terrain)
                    node.Terrain->Declare(builder);
                else if (node.Draw)
                    node.Draw->Declare(builder);
            }
        },
        +[](const PassData& data, radray::RDGRasterPassContext& ctx) noexcept {
            auto& encoder = ctx.GetEncoder();
            const auto& vp = data.InitialViewport;
            encoder.SetViewport({float(vp.X), float(vp.Y), float(vp.Width), float(vp.Height), 0, 1});
            encoder.SetScissor(data.Area);
            ImmediatePassStateCache cache{};
            cache.SeedScissor(data.Area);
            for (size_t i = 0; i < data.Nodes.size(); ++i) {
                const auto& node = data.Nodes[i];
                if (node.HasViewport) {
                    const auto w = node.Viewport.Width ? node.Viewport.Width : data.Targets.Width;
                    const auto h = node.Viewport.Height ? node.Viewport.Height : data.Targets.Height;
                    encoder.SetViewport({float(node.Viewport.X), float(node.Viewport.Y), float(w), float(h), 0, 1});
                } else if (node.TimestampIndex != UINT32_MAX) {
                    if (data.Timestamps) data.Timestamps->WriteInline(*encoder.GetCommandBuffer(), node.TimestampIndex);
                } else if (node.Terrain) {
                    encoder.SetScissor(data.Area);
                    if (!node.Terrain->RecordPrepared(encoder, data.Prepared[i])) return false;
                    cache.Invalidate();
                    cache.SeedScissor(data.Area);
                } else if (node.Draw) {
                    if (!node.Draw->Record(encoder, cache)) return false;
                }
            }
            return encoder.IsValid();
        },
        +[](PassData& data, radray::RDGPrepareContext& ctx) noexcept {
            for (size_t i = 0; i < data.Nodes.size(); ++i) {
                const auto& node = data.Nodes[i];
                if (node.Terrain && !node.Terrain->PrepareInto(ctx, data.Targets, data.DepthFormat, data.Prepared[i])) {
                    RADRAY_ERR_LOG("{}: failed to prepare managed terrain", data.Name);
                    return false;
                }
                if (node.Draw && !node.Draw->Prepare(ctx, data.DepthFormat)) {
                    RADRAY_ERR_LOG("{}: failed to prepare immediate draw", data.Name);
                    return false;
                }
            }
            return true;
        });
    pass.SetRenderArea(area);
    pass.WriteColor(0, hdrColor, radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store);
    pass.WriteColor(1, reactive, radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store);
    pass.SetDepthStencil(
        mainDepth,
        radray::gpu::TextureSyncState::DepthStencilWrite(),
        clearDepth ? radray::gpu::LoadAction::Clear : radray::gpu::LoadAction::Load,
        radray::gpu::StoreAction::Store,
        depthAspects & radray::gpu::TextureAspect::Stencil ? radray::gpu::LoadAction::Load : radray::gpu::LoadAction::DontCare,
        depthAspects & radray::gpu::TextureAspect::Stencil ? radray::gpu::StoreAction::Store : radray::gpu::StoreAction::Discard,
        {depthClear, 0});
    if (hasTimestamp) {
        pass.NeverCull();
        graph.Graph.AddOrderBarrier(pass.GetHandle());
    }
    return finalViewport;
}
}  // namespace

bool ModernWorldPipeline::Configure(std::string_view json) {
    if (json.empty()) return false;
    radray::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> doc(yyjson_read(json.data(), json.size(), 0), yyjson_doc_free);
    auto* root = yyjson_doc_get_root(doc.get());
    if (!root || !yyjson_is_obj(root)) {
        RADRAY_ERR_LOG("ModernWorldPipeline configuration must be a JSON object");
        return false;
    }
    float exposureEv = 0.0f;
    TonemapMode tonemap = TonemapMode::Neutral;
    DebugView debugView = DebugView::None;
    yyjson_obj_iter iter{};
    yyjson_obj_iter_init(root, &iter);
    while (auto* key = yyjson_obj_iter_next(&iter)) {
        const std::string_view name{yyjson_get_str(key), yyjson_get_len(key)};
        auto* val = yyjson_obj_iter_get_val(key);
        if (name == "exposureEv") {
            if (!yyjson_is_num(val)) {
                RADRAY_ERR_LOG("ModernWorldPipeline: exposureEv must be a number");
                return false;
            }
            const double ev = yyjson_get_num(val);
            if (!std::isfinite(ev) || ev < -16.0 || ev > 16.0) {
                RADRAY_ERR_LOG("ModernWorldPipeline: exposureEv out of range [-16, 16]");
                return false;
            }
            exposureEv = static_cast<float>(ev);
        } else if (name == "tonemap") {
            if (!ParseChoice(val, {"neutral", "aces", "clamp"}, tonemap)) {
                RADRAY_ERR_LOG("ModernWorldPipeline: invalid tonemap mode");
                return false;
            }
        } else if (name == "debugView") {
            if (!ParseChoice(val, {"none", "scene_depth", "material_id", "normal_atlas", "roughness_metallic", "ao", "reactive_mask", "sun_sky"}, debugView)) {
                RADRAY_ERR_LOG("ModernWorldPipeline: invalid debugView");
                return false;
            }
        } else {
            RADRAY_ERR_LOG("ModernWorldPipeline: unknown config key '{}'", name);
            return false;
        }
    }
    _exposureEv = exposureEv;
    _tonemap = tonemap;
    _debugView = debugView;
    return true;
}

TranslucencyRequirements ModernWorldPipeline::Translucency() const noexcept {
    return {TransparencyModel::VanillaOrdered, true, false};
}

CanvasMode ModernWorldPipeline::Mode() const noexcept {
    return CanvasMode::LinearHdrReactive;
}

bool ModernWorldPipeline::SetupGraph(WorldGraph& graph, const CompiledWorldFrame& frame) {
    for (auto* layer : frame.Terrain) {
        if (layer && !frame.Scene->SetupGraph(graph.Graph, *layer)) return false;
    }
    if (frame.Scene && frame.Scene->DepthViews() && !frame.Rigid.empty() && !AddRigidDepth(graph, frame)) return false;
    if (!frame.HasClaimableCanvas()) return graph.Emit(frame.Begin, frame.End);

    const auto& canvas = frame.Canvas;
    const radray::Rect area{0, 0, canvas.Width, canvas.Height};
    using radray::gpu::TextureDimension;
    using radray::gpu::TextureFormat;
    using radray::gpu::TextureUse;
    const auto makeTarget = [&](TextureFormat format) {
        return graph.Graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                          .Width = canvas.Width,
                                          .Height = canvas.Height,
                                          .DepthOrArraySize = 1,
                                          .MipLevels = 1,
                                          .SampleCount = 1,
                                          .Format = format,
                                          .Usage = TextureUse::RenderTarget | TextureUse::Resource});
    };
    const auto hdrColor = makeTarget(TextureFormat::RGBA16_FLOAT);
    const auto reactive = makeTarget(TextureFormat::R8_UNORM);
    const auto depthProbe = makeTarget(TextureFormat::RGBA16_FLOAT);
    const auto mirror = graph.Imports.Import(canvas.Mirror);
    const auto mainDepth = graph.Imports.Import(canvas.Depth);

    // Emit sky prepass and prior uploads before decoding the mirror into HDR linear space.
    if (!graph.Emit(frame.Begin, canvas.First)) return false;
    graph.Graph.AddClearColor(reactive, {}, radray::RDGAttachmentSlice{0, 0, 1});
    bool ready = true;
    if (canvas.ClearColor) {
        graph.Graph.AddClearColor(hdrColor, canvas.ColorClearValue, radray::RDGAttachmentSlice{0, 0, 1});
    } else {
        ready = frame.Scene ? DecodeCanvas(graph, frame.Scene->Context(), mirror, hdrColor)
                            : OutputPassResources::TransferCanvas(graph.Graph, graph.Shaders, mirror, hdrColor, false);
    }
    if (!ready) return false;

    auto& scratch = graph.Imports.Slot().GetScratchMemoryResource();
    std::pmr::vector<NodeRef> claimed(&scratch);
    std::pmr::vector<size_t> cmdIndices(&scratch);
    size_t afterLastClaimed = canvas.First;
    size_t split = 0;
    bool foundSplit = false;
    for (const auto& node : frame.Nodes) {
        if (!node.ClaimedCanvas || (!node.Terrain && !node.Draw && !node.HasViewport && node.TimestampIndex == UINT32_MAX)) continue;
        if (!foundSplit && IsTranslucentBoundary(node)) {
            split = claimed.size();
            foundSplit = true;
        }
        claimed.push_back({node.Terrain, node.Draw, node.HasViewport, node.Viewport, node.TimestampIndex});
        cmdIndices.push_back(node.CommandIndex);
        afterLastClaimed = std::max(afterLastClaimed, node.CommandIndex + 1);
    }
    if (!foundSplit) split = claimed.size();
    afterLastClaimed = std::min(afterLastClaimed, frame.End);

    const size_t splitCmd = split < cmdIndices.size() ? std::clamp(cmdIndices[split], canvas.First, afterLastClaimed) : afterLastClaimed;
    if (graph.EmitSideEffects && !graph.EmitSideEffects(canvas.First, splitCmd)) return false;

    const auto opaqueNodes = std::span<const NodeRef>(claimed.data(), split);
    const auto translucentNodes = std::span<const NodeRef>(claimed.data() + split, claimed.size() - split);
    radray::Rect nextViewport = area;
    if (!opaqueNodes.empty()) {
        nextViewport = AddGeometryPass(graph, "Modern.Opaque", opaqueNodes, hdrColor, reactive, mainDepth, area, area, canvas.ClearDepth, canvas.DepthClearValue);
    } else if (canvas.ClearDepth) {
        graph.Graph.AddClearDepthStencil(mainDepth, {canvas.DepthClearValue, 0}, true, false);
    }

    // Pass 2: sample MainDepth as SRV between opaque and translucent geometry.
    auto* modernBuiltin = graph.Shaders.Builtin("luciora:modern");
    const auto* probeShader = modernBuiltin ? modernBuiltin->Find("luciora:modern_depth_probe", 0) : nullptr;
    const auto* resolveShader = modernBuiltin ? modernBuiltin->Find("luciora:modern_resolve", 0) : nullptr;
    if (!probeShader || !resolveShader) {
        RADRAY_ERR_LOG("Missing luciora:modern builtin shaders");
        return false;
    }
    const radray::RDGTextureViewDescriptor depthSrv{
        .Dim = TextureDimension::Dim2D,
        .Range = {0, 1, 0, 1, radray::gpu::TextureAspect::Depth}};
    const KernelPass::Binding probeInput{.Name = "MainDepth", .Texture = mainDepth, .View = depthSrv};
    const KernelPass::Target probeTarget{.Texture = depthProbe, .Load = radray::gpu::LoadAction::DontCare};
    auto probeKernel = KernelPass::Create(graph.Shaders, *probeShader, 0, {&probeInput, 1});
    if (!probeKernel || !std::move(*probeKernel).AddFullscreenRaster(graph.Graph, "Modern.MidDepthProbe", area, {&probeTarget, 1})) {
        RADRAY_ERR_LOG("Failed to build Modern.MidDepthProbe pass");
        return false;
    }

    if (graph.EmitSideEffects && !graph.EmitSideEffects(splitCmd, afterLastClaimed)) return false;
    if (!translucentNodes.empty()) {
        (void)AddGeometryPass(graph, "Modern.Translucent", translucentNodes, hdrColor, reactive, mainDepth, area, nextViewport, false, 0.0f);
    }

    // Pass 4: exposure + tonemap / AOV resolve back into the external mirror.
    auto& params = FrameArray<compiler::ModernResolveParams>(graph.Imports.Slot().GetMemoryResource(), 1).front();
    params = {};
    params.ExposureScale = std::exp2(_exposureEv);
    params.TonemapMode = static_cast<uint32_t>(_tonemap);
    params.DebugView = static_cast<uint32_t>(_debugView);
    params.SunDir[1] = 1.0f;
    params.SkyColor[0] = 0.4f;
    params.SkyColor[1] = 0.6f;
    params.SkyColor[2] = 0.9f;
    if (frame.Scene && frame.Scene->HasEnvironment()) {
        const auto& env = frame.Scene->Environment();
        params.HasEnv = 1u;
        std::copy_n(env.sun_direction, 3, params.SunDir);
        params.RainLevel = env.rain_level;
        std::copy_n(env.sky_base_color, 3, params.SkyColor);
    }
    const auto paramsBuffer = FrameConstantBuffer(graph.Graph, std::as_bytes(std::span{&params, 1}));
    const radray::RDGTextureHandle blockAtlas = frame.Scene ? graph.Imports.Import(frame.Scene->Context().Block) : Companion(graph, nullptr, 0xffffffffu);
    const radray::RDGTextureHandle lightmap = frame.Scene ? graph.Imports.Import(frame.Scene->Context().Lightmap) : Companion(graph, nullptr, 0xffffffffu);
    const radray::RDGTextureHandle normalAtlas = frame.Scene ? Companion(graph, frame.Scene->Context().Normal, 0xffff8080u) : Companion(graph, nullptr, 0xffff8080u);
    const radray::RDGTextureHandle specularAtlas = frame.Scene ? Companion(graph, frame.Scene->Context().Specular, 0x000a00d9u) : Companion(graph, nullptr, 0x000a00d9u);
    const radray::RDGTextureHandle materialLut = frame.Scene ? Companion(graph, frame.Scene->Context().Lut, 0, true) : Companion(graph, nullptr, 0, true);
    const radray::RDGBufferHandle materials = frame.Scene ? ImportBuffer(*frame.Scene->Context().Materials, graph.Graph) : FallbackMaterials(graph);

    using Input = KernelPass::Binding;
    const std::array resolveBindings{
        Input{.Name = "HdrSceneColor", .Texture = hdrColor},
        Input{.Name = "ReactiveMask", .Texture = reactive},
        Input{.Name = "DepthProbe", .Texture = depthProbe},
        Input{.Name = "MainDepth", .Texture = mainDepth, .View = depthSrv},
        Input{.Name = "BlockAtlas", .Texture = blockAtlas},
        Input{.Name = "Lightmap", .Texture = lightmap},
        Input{.Name = "NormalAtlas", .Texture = normalAtlas},
        Input{.Name = "SpecularAtlas", .Texture = specularAtlas},
        Input{.Name = "Materials", .Buffer = materials},
        Input{.Name = "MaterialLut", .Texture = materialLut},
        Input{.Name = "ModernParams", .Buffer = paramsBuffer}};
    const KernelPass::Target resolveTarget{.Texture = mirror, .Load = radray::gpu::LoadAction::DontCare};
    auto resolveKernel = KernelPass::Create(graph.Shaders, *resolveShader, 0, resolveBindings);
    if (!resolveKernel || !std::move(*resolveKernel).AddFullscreenRaster(graph.Graph, "Modern.Resolve", area, {&resolveTarget, 1})) {
        RADRAY_ERR_LOG("Failed to build Modern.Resolve pass");
        return false;
    }

    graph.Graph.MarkOutput(mirror);
    if (canvas.Depth->Texture) graph.Graph.MarkOutput(mainDepth);
    // Modern.Resolve currently writes exposure/tonemap/debugView only into mirror.
    graph.Display = {};
    return afterLastClaimed == frame.End || graph.Emit(afterLastClaimed, frame.End);
}
}  // namespace luciora
