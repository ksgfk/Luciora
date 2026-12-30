#include "world/titan_world_pipeline.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string_view>

#include <radray/logger.h>
#include <yyjson.h>

#include "abi/exception.h"
#include "graph/frame_upload.h"
#include "pipeline/immediate_draw.h"
#include "pipeline/luisa_pass.h"
#include "pipeline/raster_records.h"
#include "tape/output_pass.h"
#include "world/rigid_depth.h"
#include "world/titan_rigid_gbuffer.h"
#include "world/world_pipeline_registry.h"
#include "world/world_renderer.h"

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
    size_t index = 0u;
    for (auto candidate : names) {
        if (text == candidate) {
            out = static_cast<Enum>(index);
            return true;
        }
        ++index;
    }
    return false;
}

radray::RDGTextureHandle MakeSolidTexture(WorldGraph& graph, uint32_t color, radray::gpu::TextureFormat format, size_t byteSize) {
    using radray::gpu::TextureUse;
    auto handle = graph.Graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D,
                                             .Width = 1u,
                                             .Height = 1u,
                                             .DepthOrArraySize = 1u,
                                             .MipLevels = 1u,
                                             .SampleCount = 1u,
                                             .Format = format,
                                             .Usage = TextureUse::Resource | TextureUse::CopyDestination});
    const std::array<uint32_t, 2> payload{color, 0u};
    auto upload = radray::RDGTextureUploadSource::Generated(
        byteSize, payload, +[](const std::array<uint32_t, 2>& value, radray::RDGUploadWriteContext& ctx) noexcept {
            if (ctx.Bytes.size() > sizeof(value)) return false;
            std::memcpy(ctx.Bytes.data(), value.data(), ctx.Bytes.size());
            return true;
        });
    graph.Graph.UploadTexture(handle, {0u, 0u, 0u, 0u, 1u, 1u}, std::move(upload));
    return handle;
}

radray::RDGTextureHandle CompanionOrFallback(WorldGraph& graph, const luciora_gpu_texture* texture, uint32_t color) {
    if (texture) return graph.Imports.Import(texture);
    return MakeSolidTexture(graph, color, radray::gpu::TextureFormat::RGBA8_UNORM, 4u);
}

radray::RDGBufferHandle MakeDefaultMaterialBuffer(radray::RDGBuilder& graph) {
    // Match GpuMaterialTable.STRIDE (64 bytes = 4 x TitanMaterialWord) so Buffer<TitanMaterialWord>
    // satisfies PlanLuisaBufferBindingRange's 16-byte element stride alignment.
    luciora_material_desc def{};
    def.struct_size = sizeof(def);
    def.roughness = 0.85f;
    def.reflectance = 0.5f;
    alignas(16) std::array<uint8_t, 64> padded{};
    std::memcpy(padded.data(), &def, sizeof(def));
    return graph.CreateDynamicBuffer(
        {.MaxSize = padded.size(),
         .Usage = radray::gpu::BufferUse::Resource,
         .Alignment = sizeof(shaders::TitanMaterialWord),
         .Residency = ResolveDynamicBufferResidency()},
        radray::RDGUploadSource::Generated(
            padded.size(), padded, +[](const std::array<uint8_t, 64>& val, radray::RDGUploadWriteContext& ctx) noexcept {
                if (ctx.Bytes.size() != val.size()) return false;
                std::memcpy(ctx.Bytes.data(), val.data(), val.size());
                return true;
            }));
}

bool IsTranslucentBoundary(const WorldNode& node) noexcept {
    if (IsCrumblingOverlayNode(node)) return false;
    if (node.Terrain && node.Terrain->IsTranslucent()) return true;
    return node.AlphaMode == 2u || node.Semantic == SemanticKind::Particle;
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
    float depthClear,
    bool readOnlyDepth = false) {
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
            encoder.SetViewport({float(vp.X), float(vp.Y), float(vp.Width), float(vp.Height), 0.0f, 1.0f});
            encoder.SetScissor(data.Area);
            ImmediatePassStateCache cache{};
            cache.SeedScissor(data.Area);
            for (size_t i = 0; i < data.Nodes.size(); ++i) {
                const auto& node = data.Nodes[i];
                if (node.HasViewport) {
                    const auto w = node.Viewport.Width ? node.Viewport.Width : data.Targets.Width;
                    const auto h = node.Viewport.Height ? node.Viewport.Height : data.Targets.Height;
                    encoder.SetViewport({float(node.Viewport.X), float(node.Viewport.Y), float(w), float(h), 0.0f, 1.0f});
                } else if (node.TimestampIndex != UINT32_MAX) {
                    if (data.Timestamps) data.Timestamps->WriteInline(*encoder.GetCommandBuffer(), node.TimestampIndex);
                } else if (node.Terrain) {
                    const auto scissor = node.Terrain->Scissor();
                    encoder.SetScissor(scissor);
                    if (!node.Terrain->RecordPrepared(encoder, data.Prepared[i])) return false;
                    cache.Invalidate();
                    cache.SeedScissor(scissor);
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
        readOnlyDepth ? radray::gpu::TextureSyncState::DepthStencilRead()
                      : radray::gpu::TextureSyncState::DepthStencilWrite(),
        (!readOnlyDepth && clearDepth) ? radray::gpu::LoadAction::Clear : radray::gpu::LoadAction::Load,
        radray::gpu::StoreAction::Store,
        depthAspects & radray::gpu::TextureAspect::Stencil ? radray::gpu::LoadAction::Load : radray::gpu::LoadAction::DontCare,
        depthAspects & radray::gpu::TextureAspect::Stencil ? radray::gpu::StoreAction::Store : radray::gpu::StoreAction::Discard,
        {depthClear, 0u});
    if (hasTimestamp) {
        pass.NeverCull();
        graph.Graph.AddOrderBarrier(pass.GetHandle());
    }
    return finalViewport;
}

bool AddVisBufferPass(
    std::string_view passName,
    WorldGraph& graph,
    WorldRenderer& scene,
    LuisaRasterProgram<shaders::TitanVisBufferSolidSignature> solidProgram,
    LuisaRasterProgram<shaders::TitanVisBufferCutoutSignature> cutoutProgram,
    ManagedTerrain* solidTerrain,
    ManagedTerrain* cutoutTerrain,
    const TitanCullOutputs& cullOut,
    uint32_t solidClusterCount,
    uint32_t cutoutClusterCount,
    radray::RDGTextureHandle visBuffer,
    radray::RDGTextureHandle mainDepth,
    radray::Rect area,
    radray::gpu::LoadAction colorLoad = radray::gpu::LoadAction::Load) {
    if (!solidClusterCount && !cutoutClusterCount) return true;
    const auto depthDesc = *graph.Graph.GetTextureDescriptor(mainDepth);
    const auto& view = scene.View();
    shaders::TitanVisBufferParams vp{};
    std::copy_n(view.projection, 16, vp.Projection);
    std::copy_n(view.view_rotation, 16, vp.Rotation);
    std::copy_n(view.camera_block, 3, vp.Camera);
    std::copy_n(view.camera_fraction, 3, vp.Fraction);
    vp.UseRgss = scene.RgssEnabled() ? 1u : 0u;
    vp.Cutoff = 0.5f;
    if (solidTerrain) vp.ExtendedColor = solidTerrain->IsExtendedColor() ? 1u : 0u;
    if (cutoutTerrain) {
        vp.ExtendedColor = cutoutTerrain->IsExtendedColor() ? 1u : vp.ExtendedColor;
        const auto& atlasTex = cutoutTerrain->AtlasImage().Texture;
        if (atlasTex) {
            vp.PixelSize[0] = 1.0f / float(atlasTex->Desc.Width);
            vp.PixelSize[1] = 1.0f / float(atlasTex->Desc.Height);
        }
    }

    radray::RDGTextureHandle cutoutAtlas{};
    if (cutoutClusterCount && cutoutTerrain) {
        cutoutTerrain->Import(graph.Graph, graph.Imports);
        cutoutAtlas = cutoutTerrain->AtlasImage().Handle;
    }

    struct VisPassData {
        WorldRenderer* Scene;
        bool NarrowQuadrilateralLines;
        bool UseIndirectCount;
        LuisaRasterProgram<shaders::TitanVisBufferSolidSignature> SolidProgram;
        LuisaRasterProgram<shaders::TitanVisBufferCutoutSignature> CutoutProgram;
        LuisaGlobalAllocation SolidGlobals;
        LuisaGlobalAllocation CutoutGlobals;
        radray::RDGBufferHandle Clusters;
        radray::RDGBufferHandle IndirectArgs;
        radray::RDGBufferHandle IndirectCounts;
        uint32_t SolidCount;
        uint32_t CutoutCount;
        uint32_t MaxDrawIndirectCount;
        radray::RDGTextureHandle CutoutAtlas;
        const ManagedTerrain* CutoutTerrain;
        shaders::TitanVisBufferParams Params;
        radray::gpu::TextureFormat DepthFormat;
        radray::Rect Area;
        radray::Rect SolidScissor;
        radray::Rect CutoutScissor;
        radray::gpu::GraphicsPipelineState* SolidPso{};
        radray::gpu::GraphicsPipelineState* CutoutPso{};
        LuisaPreparedBinding SolidPrepared{};
        LuisaPreparedBinding CutoutPrepared{};
        radray::gpu::IndexBufferView IndexView{};
        radray::gpu::VertexBufferBinding ClusterVbv{};
        radray::RDGBufferSlice IndirectArgsSlice{};
        radray::RDGBufferSlice IndirectCountsSlice{};
    };

    const auto solidGlobals = solidClusterCount ? AllocateLuisaGlobalBuffer(graph.Graph, *solidProgram.Object(), 1u) : LuisaGlobalAllocation{};
    const auto cutoutGlobals = cutoutClusterCount ? AllocateLuisaGlobalBuffer(graph.Graph, *cutoutProgram.Object(), 1u) : LuisaGlobalAllocation{};
    const uint32_t maxIndirect = std::max(1u, graph.Luisa.Caps().MaxDrawIndirectCount);
    const bool narrowQuadLines = graph.Luisa.Caps().NarrowQuadrilateralLines;

    const radray::Rect solidScissor = solidClusterCount && solidTerrain ? solidTerrain->Scissor() : area;
    const radray::Rect cutoutScissor = cutoutClusterCount && cutoutTerrain ? cutoutTerrain->Scissor() : area;
    auto pass = graph.Graph.AddRasterPass(
        passName,
        VisPassData{
            &scene, narrowQuadLines, cullOut.UseIndirectCount, solidProgram, cutoutProgram, solidGlobals, cutoutGlobals,
            cullOut.SurvivingClusters, cullOut.IndirectArgs, cullOut.IndirectCounts,
            solidClusterCount, cutoutClusterCount, maxIndirect,
            cutoutAtlas, cutoutTerrain, vp, depthDesc.Format, area, solidScissor, cutoutScissor},
        +[](radray::RDGRasterPassBuilder& builder, VisPassData& data) {
            using radray::gpu::BufferSyncState;
            builder.ReadBuffer(data.Clusters, BufferSyncState::Vertex());
            builder.ReadBuffer(data.Scene->Indices(), BufferSyncState::Index());
            if (data.UseIndirectCount) {
                builder.ReadIndexedIndirectCount(data.IndirectArgs, data.IndirectCounts);
            } else {
                builder.ReadBuffer(data.IndirectArgs, BufferSyncState::Indirect());
            }
            if (data.Scene->BindlessSlotTable().IsValid()) builder.ReadBuffer(data.Scene->BindlessSlotTable(), BufferSyncState::ShaderRead());
            if (data.Scene->BindlessBufferMeta().IsValid()) builder.ReadBuffer(data.Scene->BindlessBufferMeta(), BufferSyncState::ShaderRead());
            for (const auto& h : data.Scene->TerrainPageHandles()) {
                builder.ReadBuffer(h, BufferSyncState::ShaderRead());
            }
            if (data.SolidCount && data.SolidGlobals.IsValid()) {
                builder.ReadBuffer(data.SolidGlobals.Buffer, BufferSyncState::ShaderRead());
            }
            if (data.CutoutCount) {
                if (data.CutoutGlobals.IsValid()) builder.ReadBuffer(data.CutoutGlobals.Buffer, BufferSyncState::ShaderRead());
                builder.ReadTexture(
                    data.CutoutAtlas,
                    radray::gpu::SubresourceRange::AllSub(),
                    radray::gpu::TextureSyncState::ShaderRead(
                        radray::gpu::PipelineStage::VertexShader | radray::gpu::PipelineStage::PixelShader));
            }
        },
        +[](const VisPassData& data, radray::RDGRasterPassContext& ctx) noexcept {
            auto& encoder = ctx.GetEncoder();
            encoder.SetViewport({float(data.Area.X), float(data.Area.Y),
                                 float(data.Area.Width), float(data.Area.Height), 0.0f, 1.0f});
            encoder.SetScissor(data.Area);
            encoder.BindIndexBuffer(data.IndexView);
            const auto emitIndirectFallback = [&](uint64_t baseOffset, uint32_t total) {
                for (uint32_t off = 0u; off < total; off += data.MaxDrawIndirectCount) {
                    const uint32_t chunk = std::min(data.MaxDrawIndirectCount, total - off);
                    encoder.DrawIndexedIndirect(data.IndirectArgsSlice.Buffer.Get(), baseOffset + uint64_t{off} * sizeof(TerrainArgument), chunk);
                }
            };
            if (data.SolidCount) {
                encoder.SetScissor(data.SolidScissor);
                encoder.BindGraphicsPipelineState(data.SolidPso);
                if (!BindPreparedLuisa(encoder, data.SolidPrepared)) return false;
                encoder.BindVertexBuffers({&data.ClusterVbv, 1u});
                if (data.UseIndirectCount) {
                    encoder.DrawIndexedIndirectCount(
                        data.IndirectArgsSlice.Buffer.Get(), data.IndirectArgsSlice.Offset,
                        data.IndirectCountsSlice.Buffer.Get(), data.IndirectCountsSlice.Offset,
                        data.SolidCount);
                } else {
                    emitIndirectFallback(data.IndirectArgsSlice.Offset, data.SolidCount);
                }
            }
            if (data.CutoutCount) {
                encoder.SetScissor(data.CutoutScissor);
                encoder.BindGraphicsPipelineState(data.CutoutPso);
                if (!BindPreparedLuisa(encoder, data.CutoutPrepared)) return false;
                encoder.BindVertexBuffers({&data.ClusterVbv, 1u});
                const uint64_t cutoutArgOffset = data.IndirectArgsSlice.Offset + uint64_t{data.SolidCount} * sizeof(TerrainArgument);
                if (data.UseIndirectCount) {
                    encoder.DrawIndexedIndirectCount(
                        data.IndirectArgsSlice.Buffer.Get(), cutoutArgOffset,
                        data.IndirectCountsSlice.Buffer.Get(), data.IndirectCountsSlice.Offset + sizeof(uint32_t),
                        data.CutoutCount);
                } else {
                    emitIndirectFallback(cutoutArgOffset, data.CutoutCount);
                }
            }
            return encoder.IsValid();
        },
        +[](VisPassData& data, radray::RDGPrepareContext& ctx) noexcept {
            try {
                LuisaGraphicsKey key{};
                key.Primitive.FaceClockwise = radray::gpu::FrontFace::CW;
                key.Primitive.Cull = radray::gpu::CullMode::Back;
                SetPolygonMode(key.Primitive, data.NarrowQuadrilateralLines, data.Scene->WireframeEnabled());
                key.ColorTargets.push_back(radray::gpu::ColorTargetState::Default(radray::gpu::TextureFormat::R32_UINT));
                key.DepthStencil = radray::gpu::DepthStencilState{
                    .Format = data.DepthFormat,
                    .DepthCompare = radray::gpu::CompareFunction::GreaterEqual};
                key.DepthStencil->DepthTestEnable = true;
                key.DepthStencil->DepthWriteEnable = true;
                ManagedTerrain::MakeClusterVertexInput(key.VertexLayouts, key.VertexAttributes, ManagedTerrain::ClusterVertexInputMode::VisBuffer);

                data.IndexView = FrameIndexView(ctx.ResolveBuffer(data.Scene->Indices()));
                // Both SOLID ([0..SolidCount-1]) and CUTOUT ([SolidCount..Total-1]) FirstInstance values
                // index into the full surviving cluster buffer from offset 0.
                data.ClusterVbv = {0u, FrameVertexView(ctx.ResolveBuffer(data.Clusters))};
                data.IndirectArgsSlice = ctx.ResolveBuffer(data.IndirectArgs);
                if (data.UseIndirectCount) {
                    data.IndirectCountsSlice = ctx.ResolveBuffer(data.IndirectCounts);
                }

                if (data.SolidCount) {
                    data.SolidPso = data.SolidProgram.Graphics(key);
                    if (!data.SolidPso) return false;
                    auto* heapSet = data.Scene->PrepareBindlessHeap(ctx, data.SolidProgram.Object()->BindlessBufferLayout());
                    if (!heapSet) return false;
                    const LuisaBindlessInput pages{
                        .SlotTable = data.Scene->BindlessSlotTable(),
                        .BufferMetadata = data.Scene->BindlessBufferMeta(),
                        .SlotCount = data.Scene->TerrainPageCount(),
                        .BufferHeapSet = heapSet};
                    if (!PrepareLuisaBinding(ctx, BindLuisaArgs(data.SolidProgram, data.Params, pages), data.SolidGlobals, 0u, data.SolidPrepared)) {
                        return false;
                    }
                }
                if (data.CutoutCount && data.CutoutTerrain) {
                    data.CutoutPso = data.CutoutProgram.Graphics(key);
                    if (!data.CutoutPso) return false;
                    auto* heapSet = data.Scene->PrepareBindlessHeap(ctx, data.CutoutProgram.Object()->BindlessBufferLayout());
                    if (!heapSet) return false;
                    const auto& atlasImg = data.CutoutTerrain->AtlasImage();
                    const auto clampedSampling = data.CutoutTerrain->AtlasSampling();
                    auto* atlasView = GetSamplingView(ctx, *atlasImg.Texture, data.CutoutAtlas, clampedSampling);
                    if (!atlasView) return false;
                    const LuisaBindlessInput pages{
                        .SlotTable = data.Scene->BindlessSlotTable(),
                        .BufferMetadata = data.Scene->BindlessBufferMeta(),
                        .SlotCount = data.Scene->TerrainPageCount(),
                        .BufferHeapSet = heapSet};
                    const shaders::TitanVisCutoutPixelParams cutoutPx{
                        {data.Params.PixelSize[0], data.Params.PixelSize[1]},
                        data.Params.Cutoff,
                        data.Params.UseRgss};
                    const LuisaTextureInput atlasIn{
                        .Texture = data.CutoutAtlas,
                        .MaxAnisotropy = std::max(1u, clampedSampling.max_anisotropy),
                        .ExplicitReadView = atlasView};
                    if (!PrepareLuisaBinding(ctx, BindLuisaArgs(data.CutoutProgram, data.Params, pages, cutoutPx, atlasIn), data.CutoutGlobals, 0u, data.CutoutPrepared)) {
                        return false;
                    }
                }
                return true;
            } catch (...) {
                AbortUnexpectedException("TitanVisBuffer::Prepare");
            }
        });
    pass.SetRenderArea(area);
    pass.WriteColor(0, visBuffer, colorLoad, radray::gpu::StoreAction::Store);
    const auto depthAspects = radray::gpu::GetTextureFormatAspects(depthDesc.Format);
    pass.SetDepthStencil(
        mainDepth,
        radray::gpu::TextureSyncState::DepthStencilWrite(),
        radray::gpu::LoadAction::Load,
        radray::gpu::StoreAction::Store,
        depthAspects & radray::gpu::TextureAspect::Stencil ? radray::gpu::LoadAction::Load : radray::gpu::LoadAction::DontCare,
        depthAspects & radray::gpu::TextureAspect::Stencil ? radray::gpu::StoreAction::Store : radray::gpu::StoreAction::Discard,
        {0.0f, 0u});
    return true;
}

}  // namespace

bool TitanWorldPipeline::EnsurePrograms(LuisaShaderRuntime& luisa) {
    if (!_canvasProgram) _canvasProgram = luisa.Acquire(shaders::WorldCanvasShaderDesc());
    if (!_visSolidProgram) _visSolidProgram = luisa.Acquire(shaders::TitanVisBufferSolidShaderDesc());
    if (!_resolve0AProgram) _resolve0AProgram = luisa.Acquire(shaders::TitanResolve0AShaderDesc());
    if (!_tileClassifyProgram) _tileClassifyProgram = luisa.Acquire(shaders::TitanTileClassifyShaderDesc());
    if (!_deferredLightingProgram) _deferredLightingProgram = luisa.Acquire(shaders::TitanDeferredLightingShaderDesc());
    return bool(_canvasProgram) && bool(_visSolidProgram) && bool(_resolve0AProgram) &&
           bool(_tileClassifyProgram) && bool(_deferredLightingProgram);
}

void TitanWorldPipeline::InvalidateVisibleClusterCache() noexcept {
    _hasCachedVisibleClusters = false;
    _cachedVisibleCursor = {};
    _cachedVisibleBufferPtr = nullptr;
    _cachedVisiblePages.clear();
    _cachedVisibleLayers.clear();
}

void TitanWorldPipeline::ClearPendingFrameState() noexcept {
    _pendingFrame.Active = false;
    _pendingFrame.CullAction = HistoryAction::Invalidate;
    _pendingFrame.CullScene = nullptr;
    _pendingFrame.CullWidth = 0u;
    _pendingFrame.CullHeight = 0u;
    _pendingFrame.AoAction = HistoryAction::Invalidate;
    _pendingFrame.PostAction = HistoryAction::Invalidate;
    _pendingFrame.AtmosphereAction = HistoryAction::KeepFrozen;
    _pendingFrame.HeightmapAction = HistoryAction::KeepFrozen;
    _pendingFrame.VsmAction = HistoryAction::KeepFrozen;
    _pendingFrame.VisibleTouched = false;
    _pendingFrame.VisibleUploaded = false;
    _pendingFrame.VisibleBufferReallocated = false;
    _pendingFrame.VisibleCacheValid = false;
    _pendingFrame.VisibleSolidExtended = false;
    _pendingFrame.VisibleCutoutExtended = false;
    _pendingFrame.VisibleCursor = {};
    _pendingFrame.VisibleBufferPtr = nullptr;
    _pendingFrame.VisibleSolidCount = 0u;
    _pendingFrame.VisibleCutoutCount = 0u;
    _pendingFrame.VisiblePages.clear();
    _pendingFrame.VisibleLayers.clear();
    _pendingFrame.RanOrderedForward = false;
    _pendingFrame.CrumblingOverlayDraws = 0u;
}

const TitanCull& TitanWorldPipeline::Cull() const noexcept {
    return _cull;
}

const TitanVsm& TitanWorldPipeline::Vsm() const noexcept {
    return _vsm;
}

const TitanHeightmap& TitanWorldPipeline::Heightmap() const noexcept {
    return _heightmap;
}

const TitanPostProcess& TitanWorldPipeline::PostProcess() const noexcept {
    return _postProcess;
}

bool TitanWorldPipeline::HasCachedVisibleClusters() const noexcept {
    return _hasCachedVisibleClusters;
}

bool TitanWorldPipeline::HasPendingFrameState() const noexcept {
    return _pendingFrame.Active;
}

uint64_t TitanWorldPipeline::VisibleClusterCapacity() const noexcept {
    return _visibleClusterCapacity;
}

uint64_t TitanWorldPipeline::VisibleClusterUploadCount() const noexcept {
    return _visibleClusterUploadCount;
}

bool TitanWorldPipeline::LastFrameRanOrderedForward() const noexcept {
    return _lastFrameRanOrderedForward;
}

uint32_t TitanWorldPipeline::LastFrameCrumblingOverlayDraws() const noexcept {
    return _lastFrameCrumblingOverlayDraws;
}

void TitanWorldPipeline::OnDeactivate() noexcept {
    ClearPendingFrameState();
    _ao.Reset();
    _atmosphere.Reset();
    _cull.Reset();
    _heightmap.Reset();
    _vsm.Reset();
    _postProcess.Reset();
    _visibleClusterBuffer = {};
    _visibleClusterCapacity = 0u;
    _hasCachedVisibleClusters = false;
    _cachedVisibleSolidExtended = false;
    _cachedVisibleCutoutExtended = false;
    _cachedVisibleCursor = {};
    _cachedVisibleBufferPtr = nullptr;
    _cachedVisibleSolidCount = 0u;
    _cachedVisibleCutoutCount = 0u;
    _cachedVisiblePages.clear();
    _cachedVisibleLayers.clear();
    _visibleClusterUploadCount = 0u;
    _lastFrameRanOrderedForward = false;
    _lastFrameCrumblingOverlayDraws = 0u;
}

void TitanWorldPipeline::CommitFrameState() noexcept {
    if (!_pendingFrame.Active) return;

    // Tier 1: Temporal screen caches (Prev Hi-Z, CORTAO temporal history, Post auto-exposure).
    if (_pendingFrame.CullAction == HistoryAction::Commit && _pendingFrame.CullScene != nullptr) {
        _cull.CommitHistory(*_pendingFrame.CullScene, _pendingFrame.CullWidth, _pendingFrame.CullHeight);
    } else if (_pendingFrame.CullAction == HistoryAction::Invalidate) {
        _cull.InvalidateHistory();
    }

    if (_pendingFrame.AoAction == HistoryAction::Commit) {
        _ao.CommitState();
    } else if (_pendingFrame.AoAction == HistoryAction::Invalidate) {
        _ao.InvalidateHistory();
    }

    if (_pendingFrame.PostAction == HistoryAction::Commit) {
        _postProcess.CommitState();
    } else if (_pendingFrame.PostAction == HistoryAction::Invalidate) {
        _postProcess.InvalidateHistory();
    }

    // Tier 2: Static world caches (Atmosphere LUTs, Heightmap clipmap, VSM 4096^2 atlas/clusters).
    if (_pendingFrame.AtmosphereAction == HistoryAction::Commit) {
        _atmosphere.CommitState();
    }

    if (_pendingFrame.HeightmapAction == HistoryAction::Commit) {
        _heightmap.CommitState();
    } else if (_pendingFrame.HeightmapAction == HistoryAction::Invalidate) {
        _heightmap.Invalidate();
    }

    if (_pendingFrame.VsmAction == HistoryAction::Commit) {
        _vsm.CommitState();
    } else if (_pendingFrame.VsmAction == HistoryAction::Invalidate) {
        _vsm.InvalidateCache();
    } else {
        _vsm.ClearTransientState();
    }

    // Tier 3: Visible cluster cache.
    if (_pendingFrame.VisibleTouched) {
        if (_pendingFrame.VisibleUploaded) {
            ++_visibleClusterUploadCount;
        }
        if (_pendingFrame.VisibleCacheValid) {
            if (_pendingFrame.VisibleUploaded) {
                _cachedVisibleCursor = _pendingFrame.VisibleCursor;
                _cachedVisibleBufferPtr = _pendingFrame.VisibleBufferPtr;
                _cachedVisibleSolidCount = _pendingFrame.VisibleSolidCount;
                _cachedVisibleCutoutCount = _pendingFrame.VisibleCutoutCount;
                _cachedVisibleSolidExtended = _pendingFrame.VisibleSolidExtended;
                _cachedVisibleCutoutExtended = _pendingFrame.VisibleCutoutExtended;
                _cachedVisiblePages.swap(_pendingFrame.VisiblePages);
                _cachedVisibleLayers.swap(_pendingFrame.VisibleLayers);
            }
            _hasCachedVisibleClusters = true;
        } else if (_pendingFrame.VisibleUploaded || _pendingFrame.VisibleBufferReallocated) {
            InvalidateVisibleClusterCache();
        }
    }

    _lastFrameRanOrderedForward = _pendingFrame.RanOrderedForward;
    _lastFrameCrumblingOverlayDraws = _pendingFrame.CrumblingOverlayDraws;
    ClearPendingFrameState();
}

void TitanWorldPipeline::RollbackFrameState() noexcept {
    if (!_pendingFrame.Active) return;

    // Tier 1: Temporal screen caches always invalidate on failed/non-contiguous frames.
    _cull.InvalidateHistory();
    _ao.InvalidateHistory();
    _postProcess.RollbackState();

    // Tier 2: Static world caches roll back pending cursors without corrupting previously committed GPU state.
    _atmosphere.RollbackState();
    _heightmap.RollbackState();
    _vsm.RollbackState();

    // Tier 3: Visible cluster cache rolls back upload count and metadata; only invalidate if the GPU buffer
    // itself was reallocated (new buffer contains uninitialized GPU bytes).
    if (_pendingFrame.VisibleBufferReallocated) {
        InvalidateVisibleClusterCache();
    }

    ClearPendingFrameState();
}

bool TitanWorldPipeline::Configure(std::string_view json) {
    if (json.empty()) return false;
    radray::unique_ptr<yyjson_doc, decltype(&yyjson_doc_free)> doc(yyjson_read(json.data(), json.size(), 0), yyjson_doc_free);
    auto* root = yyjson_doc_get_root(doc.get());
    if (!root || !yyjson_is_obj(root)) {
        RADRAY_ERR_LOG("TitanWorldPipeline configuration must be a JSON object");
        return false;
    }

    ViewTransform viewTransform = ViewTransform::Agx;
    DebugView debugView = DebugView::None;
    bool autoExposure = true;
    float exposureEv = 0.0f;
    float minEv = -4.0f;
    float maxEv = 8.0f;
    float bloomStrength = 0.04f;
    float turbidity = 1.0f;
    AoMode aoMode = AoMode::Cortao;
    AoQuality aoQuality = AoQuality::Medium;
    float aoRadius = 2.5f;
    bool shadows = true;
    uint32_t vsmCascades = shaders::kTitanVsmMaxCascades;
    bool pcss = true;
    bool contactShadows = true;
    bool horizonShadows = true;

    const auto readFloat = [](yyjson_val* val, const char* field, double lo, double hi, float& out) {
        if (!yyjson_is_num(val)) {
            RADRAY_ERR_LOG("TitanWorldPipeline: {} must be a number", field);
            return false;
        }
        const double v = yyjson_get_num(val);
        if (!std::isfinite(v) || v < lo || v > hi) {
            RADRAY_ERR_LOG("TitanWorldPipeline: {} out of range [{}, {}]", field, lo, hi);
            return false;
        }
        out = static_cast<float>(v);
        return true;
    };

    yyjson_obj_iter iter{};
    yyjson_obj_iter_init(root, &iter);
    while (auto* key = yyjson_obj_iter_next(&iter)) {
        const std::string_view name{yyjson_get_str(key), yyjson_get_len(key)};
        auto* val = yyjson_obj_iter_get_val(key);
        if (name == "viewTransform") {
            if (!ParseChoice(val, {"agx", "agx_punchy", "tony_mc_mapface", "pbr_neutral", "aces", "clamp"}, viewTransform)) {
                RADRAY_ERR_LOG("TitanWorldPipeline: invalid viewTransform");
                return false;
            }
        } else if (name == "debugView") {
            if (!ParseChoice(val, {"none", "vis_clusters", "tile_classification", "albedo", "world_normal", "geometric_normal", "roughness_metallic", "ao", "material_id", "emissive_lightmap", "motion_vectors", "sky_aerial_lut", "exposure_histogram", "direct_shadow", "vsm_pages", "height_clipmap", "cortao", "bent_normal"},
                             debugView)) {
                RADRAY_ERR_LOG("TitanWorldPipeline: invalid debugView");
                return false;
            }
        } else if (name == "autoExposure") {
            if (!yyjson_is_bool(val)) {
                RADRAY_ERR_LOG("TitanWorldPipeline: autoExposure must be a boolean");
                return false;
            }
            autoExposure = yyjson_get_bool(val);
        } else if (name == "exposureEv") {
            if (!readFloat(val, "exposureEv", -16.0, 16.0, exposureEv)) return false;
        } else if (name == "minEv") {
            if (!readFloat(val, "minEv", -16.0, 16.0, minEv)) return false;
        } else if (name == "maxEv") {
            if (!readFloat(val, "maxEv", -16.0, 16.0, maxEv)) return false;
        } else if (name == "bloomStrength") {
            if (!readFloat(val, "bloomStrength", 0.0, 1.0, bloomStrength)) return false;
        } else if (name == "atmosphereTurbidity") {
            if (!readFloat(val, "atmosphereTurbidity", 0.1, 10.0, turbidity)) return false;
        } else if (name == "ao") {
            if (!ParseChoice(val, {"cortao", "off"}, aoMode)) {
                RADRAY_ERR_LOG("TitanWorldPipeline: invalid ao mode");
                return false;
            }
        } else if (name == "aoQuality") {
            if (!ParseChoice(val, {"low", "medium", "high"}, aoQuality)) {
                RADRAY_ERR_LOG("TitanWorldPipeline: invalid aoQuality");
                return false;
            }
        } else if (name == "aoRadius") {
            if (!readFloat(val, "aoRadius", 0.5, 8.0, aoRadius)) return false;
        } else if (name == "shadows") {
            if (!yyjson_is_bool(val)) {
                RADRAY_ERR_LOG("TitanWorldPipeline: shadows must be a boolean");
                return false;
            }
            shadows = yyjson_get_bool(val);
        } else if (name == "vsmCascades") {
            if (!yyjson_is_uint(val)) {
                RADRAY_ERR_LOG("TitanWorldPipeline: vsmCascades must be an unsigned integer");
                return false;
            }
            const uint64_t v = yyjson_get_uint(val);
            if (v < shaders::kTitanVsmMinCascades || v > shaders::kTitanVsmMaxCascades) {
                RADRAY_ERR_LOG("TitanWorldPipeline: vsmCascades out of range [{}, {}]",
                               shaders::kTitanVsmMinCascades, shaders::kTitanVsmMaxCascades);
                return false;
            }
            vsmCascades = static_cast<uint32_t>(v);
        } else if (name == "pcss") {
            if (!yyjson_is_bool(val)) {
                RADRAY_ERR_LOG("TitanWorldPipeline: pcss must be a boolean");
                return false;
            }
            pcss = yyjson_get_bool(val);
        } else if (name == "contactShadows") {
            if (!yyjson_is_bool(val)) {
                RADRAY_ERR_LOG("TitanWorldPipeline: contactShadows must be a boolean");
                return false;
            }
            contactShadows = yyjson_get_bool(val);
        } else if (name == "horizonShadows") {
            if (!yyjson_is_bool(val)) {
                RADRAY_ERR_LOG("TitanWorldPipeline: horizonShadows must be a boolean");
                return false;
            }
            horizonShadows = yyjson_get_bool(val);
        } else {
            RADRAY_ERR_LOG("TitanWorldPipeline: unknown config key '{}'", name);
            return false;
        }
    }
    if (minEv > maxEv) {
        RADRAY_ERR_LOG("TitanWorldPipeline: minEv ({}) exceeds maxEv ({})", minEv, maxEv);
        return false;
    }

    _viewTransform = viewTransform;
    _debugView = debugView;
    _autoExposure = autoExposure;
    _exposureEv = exposureEv;
    _minEv = minEv;
    _maxEv = maxEv;
    _bloomStrength = bloomStrength;
    _atmosphereTurbidity = turbidity;
    _aoMode = aoMode;
    _aoQuality = aoQuality;
    _aoRadius = aoRadius;
    _shadows = shadows;
    _vsmCascades = vsmCascades;
    _pcss = pcss;
    _contactShadows = contactShadows;
    _horizonShadows = horizonShadows;
    return true;
}

TranslucencyRequirements TitanWorldPipeline::Translucency() const noexcept {
    return {TransparencyModel::VanillaOrdered};
}

CanvasMode TitanWorldPipeline::Mode() const noexcept {
    return CanvasMode::LinearHdrReactive;
}

bool TitanWorldPipeline::SetupGraph(WorldGraph& graph, const CompiledWorldFrame& frame) {
    if (_pendingFrame.Active) {
        RollbackFrameState();
    }
    ClearPendingFrameState();
    _pendingFrame.Active = true;
    bool setupSucceeded = false;
    struct SetupFailGuard {
        TitanWorldPipeline& Self;
        bool& Succeeded;
        ~SetupFailGuard() noexcept {
            if (!Succeeded) {
                Self.RollbackFrameState();
            }
        }
    } setupGuard{*this, setupSucceeded};

    const auto& devCaps = graph.Luisa.Caps();
    if (!devCaps.DescriptorIndexing ||
        devCaps.MaxBindlessBufferDescriptors < LuisaShaderRuntime::kMaxBindlessDescriptors ||
        !devCaps.IndirectDraw || !devCaps.IndirectFirstInstance ||
        devCaps.MaxDrawIndirectCount == 0u ||
        devCaps.MaxColorAttachments < kTitanMinColorAttachments ||
        !graph.Luisa.ValidateBindlessBufferSupport() ||
        !graph.Luisa.ValidateIndependentBlendSupport() ||
        (frame.Scene && !frame.Scene->BindlessEnabled())) {
        RADRAY_ERR_LOG(
            "luciora:titan requires DescriptorIndexing (>= {} bindless descriptors), IndirectDraw, IndirectFirstInstance, IndependentBlend, and >= {} color attachments (MaxColorAttachments={}, MaxBindlessBufferDescriptors={})",
            LuisaShaderRuntime::kMaxBindlessDescriptors,
            kTitanMinColorAttachments,
            devCaps.MaxColorAttachments,
            devCaps.MaxBindlessBufferDescriptors);
        return false;
    }
    if (frame.UsesImprovedTransparency()) {
        RADRAY_ERR_LOG(
            "luciora:titan requires classic ordered transparency (VanillaOrdered); Improved Transparency (Tiled OIT) is unsupported (worldTiledPass={}, sceneFlag={})",
            frame.HasWorldTiledPass,
            frame.Scene ? frame.Scene->View().use_improved_transparency : 0u);
        return false;
    }
    for (const auto& node : frame.Nodes) {
        if (static_cast<uint32_t>(node.Semantic) == 3u) {
            RADRAY_ERR_LOG("luciora:titan rejected retired ExternalTerrain semantic; pure-vanilla terrain ownership is required");
            return false;
        }
    }

    const bool heightmapEnabled = (_shadows && _horizonShadows) || _debugView == DebugView::HeightClipmap;

    if (!frame.HasClaimableCanvas()) {
        for (const auto& node : frame.Nodes) {
            if (node.Terrain && !frame.Scene->SetupGraph(graph.Graph, graph.Imports, *node.Terrain)) return false;
        }
        for (uint32_t layer = 0u; layer < LUCIORA_LAYER_COUNT; ++layer) {
            if ((frame.SynthesizedTerrainMask & (1u << layer)) != 0u && frame.Terrain[layer] &&
                !frame.Scene->SetupGraph(graph.Graph, graph.Imports, *frame.Terrain[layer])) {
                return false;
            }
        }
        if (frame.Scene && frame.Scene->DepthViews() && !frame.Rigid.empty() && !AddRigidDepth(graph, frame)) return false;
        if (!graph.Emit(frame.Begin, frame.End)) return false;

        // Temporary 0B frame: immediately invalidate Tier 1 temporal screen caches while freezing
        // Tier 2 static world caches (VSM / Heightmap / Atmosphere) and Tier 3 visible cluster cache
        // so 0A recovery replays DirtySectionJournal instead of wiping persistent world state.
        _pendingFrame.CullAction = HistoryAction::Invalidate;
        _pendingFrame.AoAction = HistoryAction::Invalidate;
        _pendingFrame.PostAction = HistoryAction::Invalidate;
        _pendingFrame.AtmosphereAction = HistoryAction::KeepFrozen;
        _pendingFrame.HeightmapAction = heightmapEnabled ? HistoryAction::KeepFrozen : HistoryAction::Invalidate;
        _pendingFrame.VsmAction = _shadows ? HistoryAction::KeepFrozen : HistoryAction::Invalidate;
        setupSucceeded = true;
        return true;
    }

    const auto& canvas = frame.Canvas;
    auto& scratch = graph.Imports.Slot().GetScratchMemoryResource();
    std::pmr::vector<WorldNode> claimedWorldNodes(&scratch);
    std::pmr::vector<size_t> passCmds(&scratch);
    size_t afterLastClaimed = canvas.First;
    size_t split = 0u;
    bool foundSplit = false;
    for (const auto& node : frame.Nodes) {
        if (!node.ClaimedCanvas || (!node.Terrain && !node.Draw && !node.HasViewport && node.TimestampIndex == UINT32_MAX)) continue;
        if (!foundSplit && IsTranslucentBoundary(node)) {
            split = claimedWorldNodes.size();
            foundSplit = true;
        }
        const size_t passCmd = graph.PassCommandIndex ? graph.PassCommandIndex(node.Pass, node.CommandIndex) : node.CommandIndex;
        claimedWorldNodes.push_back(node);
        passCmds.push_back(passCmd);
        afterLastClaimed = std::max(afterLastClaimed, passCmd + 1u);
    }
    if (!foundSplit) split = claimedWorldNodes.size();
    afterLastClaimed = std::min(afterLastClaimed, frame.End);

    const size_t splitCmd = split < passCmds.size() ? std::clamp(passCmds[split], canvas.First, afterLastClaimed) : afterLastClaimed;

    const auto opaqueWorldNodes = std::span<const WorldNode>(claimedWorldNodes.data(), split);
    const auto translucentWorldNodes = std::span<const WorldNode>(claimedWorldNodes.data() + split, claimedWorldNodes.size() - split);

    // Verify draw sequence safety before splitting into Deferred VisBuffer / CrumblingOverlay / Translucent:
    // 1) Any opaque depth-writing geometry after a translucent boundary prevents clean pre/post-translucent separation.
    // 2) Multiple opaque Titan terrain draws of the same kind require forward ordered rendering for opaque draws,
    //    while still permitting post-lighting CrumblingOverlay + Translucent separation whenever no opaque-after-translucent
    //    interleaving, same-split resource overwrite, or irreconcilable inline timestamp conflict exists.
    bool opaqueAfterTranslucent = false;
    for (const auto& node : translucentWorldNodes) {
        if (node.Terrain && !node.Terrain->IsTranslucent()) {
            opaqueAfterTranslucent = true;
            break;
        }
        if (node.Draw && !IsCrumblingOverlayNode(node) && !IsTranslucentBoundary(node)) {
            const auto* st = node.Draw->PipelineState();
            if (st && st->Depth.has_value() && st->Depth->DepthWriteEnable) {
                opaqueAfterTranslucent = true;
                break;
            }
        }
    }
    uint32_t solidTerrainNodes = 0u;
    uint32_t cutoutTerrainNodes = 0u;
    for (const auto& node : opaqueWorldNodes) {
        if (node.Terrain && node.Terrain->IsTitan() && !node.Terrain->IsTranslucent()) {
            if (node.Terrain->IsCutout()) {
                ++cutoutTerrainNodes;
            } else {
                ++solidTerrainNodes;
            }
        }
    }

    // Check crumbling relocation safety: same-split intervening resource writes and inline timestamp ordering constraints.
    size_t lastPreSplitNonCrumblingDraw = SIZE_MAX;
    size_t firstPreSplitCrumbling = SIZE_MAX;
    size_t lastPostSplitCrumbling = SIZE_MAX;
    bool crumblingOverwriteHazard = false;
    for (size_t i = 0u; i < claimedWorldNodes.size(); ++i) {
        const auto& n = claimedWorldNodes[i];
        if (IsCrumblingOverlayNode(n)) {
            if (i < split) {
                if (firstPreSplitCrumbling == SIZE_MAX) firstPreSplitCrumbling = i;
            } else {
                lastPostSplitCrumbling = i;
            }
            if (!crumblingOverwriteHazard && graph.HasInterveningWrite && n.Draw) {
                const size_t execSideEffectEnd = (i < split) ? splitCmd : afterLastClaimed;
                if (graph.HasInterveningWrite(*n.Draw, passCmds[i] + 1u, execSideEffectEnd)) {
                    crumblingOverwriteHazard = true;
                }
            }
        } else if (i < split && (n.Terrain || n.Draw)) {
            lastPreSplitNonCrumblingDraw = i;
        }
    }

    std::pmr::vector<bool> relocateTimestampToPreCrumbling(claimedWorldNodes.size(), false, &scratch);
    bool crumblingTimestampConflict = false;
    if (firstPreSplitCrumbling != SIZE_MAX || lastPostSplitCrumbling != SIZE_MAX) {
        for (size_t i = 0u; i < claimedWorldNodes.size(); ++i) {
            const auto& n = claimedWorldNodes[i];
            if (n.TimestampIndex == UINT32_MAX) continue;
            if (i < split) {
                const bool afterLastPreOpaque = (lastPreSplitNonCrumblingDraw == SIZE_MAX) || (i > lastPreSplitNonCrumblingDraw);
                if (afterLastPreOpaque) {
                    if (firstPreSplitCrumbling != SIZE_MAX) {
                        relocateTimestampToPreCrumbling[i] = true;
                    }
                } else if (firstPreSplitCrumbling != SIZE_MAX && firstPreSplitCrumbling < i) {
                    crumblingTimestampConflict = true;
                    break;
                }
            } else if (lastPostSplitCrumbling != SIZE_MAX && i < lastPostSplitCrumbling) {
                crumblingTimestampConflict = true;
                break;
            }
        }
    }

    const bool canSeparateCrumblingAndTranslucent = !opaqueAfterTranslucent && !crumblingOverwriteHazard && !crumblingTimestampConflict;
    const bool safeDeferredOrder = canSeparateCrumblingAndTranslucent && solidTerrainNodes <= 1u && cutoutTerrainNodes <= 1u;

    std::pmr::vector<bool> visHandled(split, false, &scratch);
    ManagedTerrain* solidTerrain = nullptr;
    ManagedTerrain* cutoutTerrain = nullptr;
    if (safeDeferredOrder && frame.Scene && frame.Scene->BindlessEnabled()) {
        for (size_t i = 0; i < split; ++i) {
            auto* t = opaqueWorldNodes[i].Terrain;
            if (t && t->IsTitan() && !t->IsTranslucent()) {
                if (t->IsCutout()) {
                    cutoutTerrain = t;
                } else {
                    solidTerrain = t;
                }
                visHandled[i] = true;
            }
        }
    }

    for (const auto& node : frame.Nodes) {
        if (!node.Terrain) continue;
        const bool skipMainUpload = safeDeferredOrder && (node.Terrain == solidTerrain || node.Terrain == cutoutTerrain);
        if (!frame.Scene->SetupGraph(graph.Graph, graph.Imports, *node.Terrain, skipMainUpload)) return false;
    }
    for (uint32_t layer = 0u; layer < LUCIORA_LAYER_COUNT; ++layer) {
        if ((frame.SynthesizedTerrainMask & (1u << layer)) != 0u && frame.Terrain[layer] &&
            !frame.Scene->SetupGraph(graph.Graph, graph.Imports, *frame.Terrain[layer])) {
            return false;
        }
    }
    if (frame.Scene && frame.Scene->DepthViews() && !frame.Rigid.empty() && !AddRigidDepth(graph, frame)) return false;
    if (!EnsurePrograms(graph.Luisa)) {
        RADRAY_ERR_LOG("Failed acquiring luciora:titan Luisa programs");
        return false;
    }

    const radray::Rect area{0, 0, canvas.Width, canvas.Height};
    using radray::gpu::TextureDimension;
    using radray::gpu::TextureFormat;
    using radray::gpu::TextureUse;

    const auto makeTarget = [&](uint32_t w, uint32_t h, TextureFormat format, radray::gpu::TextureUses usage) {
        return graph.Graph.CreateTexture({.Dim = TextureDimension::Dim2D,
                                          .Width = w,
                                          .Height = h,
                                          .DepthOrArraySize = 1u,
                                          .MipLevels = 1u,
                                          .SampleCount = 1u,
                                          .Format = format,
                                          .Usage = usage});
    };
    const auto kSurfaceUsage = TextureUse::RenderTarget | TextureUse::Resource | TextureUse::UnorderedAccess;
    const auto preHdr0A = makeTarget(canvas.Width, canvas.Height, TextureFormat::RGBA16_FLOAT, kSurfaceUsage);
    const auto hdrColor = makeTarget(canvas.Width, canvas.Height, TextureFormat::RGBA16_FLOAT, kSurfaceUsage);
    const auto reactive = makeTarget(canvas.Width, canvas.Height, TextureFormat::R8_UNORM, kSurfaceUsage);
    const auto visBuffer = makeTarget(canvas.Width, canvas.Height, TextureFormat::R32_UINT, kSurfaceUsage);
    const auto gbufferA = makeTarget(canvas.Width, canvas.Height, TextureFormat::RGBA8_UNORM, kSurfaceUsage);
    const auto gbufferB = makeTarget(canvas.Width, canvas.Height, TextureFormat::RGBA16_UINT, kSurfaceUsage);
    const auto gbufferC = makeTarget(canvas.Width, canvas.Height, TextureFormat::RGBA16_UINT, kSurfaceUsage);
    const auto velocity = makeTarget(canvas.Width, canvas.Height, TextureFormat::RG16_FLOAT, kSurfaceUsage);
    const uint32_t tileW = (canvas.Width + 7u) / 8u;
    const uint32_t tileH = (canvas.Height + 7u) / 8u;
    const auto tileMask = makeTarget(tileW, tileH, TextureFormat::R32_UINT, TextureUse::Resource | TextureUse::UnorderedAccess);

    const auto mirror = graph.Imports.Import(canvas.Mirror);
    const auto mainDepth = graph.Imports.Import(canvas.Depth);

    // Emit sky prepass and prior uploads before decoding the mirror into PreHdr0A.
    if (!graph.Emit(frame.Begin, canvas.First)) return false;
    graph.Graph.AddClearColor(hdrColor, {}, radray::RDGAttachmentSlice{0, 0, 1});
    graph.Graph.AddClearColor(reactive, {}, radray::RDGAttachmentSlice{0, 0, 1});
    graph.Graph.AddClearColor(visBuffer, {}, radray::RDGAttachmentSlice{0, 0, 1});
    graph.Graph.AddClearColor(gbufferA, {}, radray::RDGAttachmentSlice{0, 0, 1});
    graph.Graph.AddClearColor(gbufferB, {}, radray::RDGAttachmentSlice{0, 0, 1});
    graph.Graph.AddClearColor(gbufferC, {}, radray::RDGAttachmentSlice{0, 0, 1});
    graph.Graph.AddClearColor(velocity, {}, radray::RDGAttachmentSlice{0, 0, 1});
    if (canvas.ClearDepth) {
        graph.Graph.AddClearDepthStencil(mainDepth, {canvas.DepthClearValue, 0u}, true, false);
    }

    bool ready = true;
    if (canvas.ClearColor) {
        graph.Graph.AddClearColor(preHdr0A, canvas.ColorClearValue, radray::RDGAttachmentSlice{0, 0, 1});
    } else if (frame.Scene) {
        const LuisaTextureInput sceneInput{.Texture = mirror};
        const LuisaTarget outputTarget{.Texture = preHdr0A, .Load = radray::gpu::LoadAction::Clear};
        ready = AddLuisaFullscreenPass(graph.Graph, "World.Canvas", BindLuisaArgs(_canvasProgram, sceneInput), area, {&outputTarget, 1});
    } else {
        ready = OutputPassResources::TransferCanvas(graph.Graph, graph.Luisa, mirror, preHdr0A, false);
    }
    if (!ready) return false;

    // Build fallback textures and material table buffer.
    const auto fallbackWhite = MakeSolidTexture(graph, 0xFFFFFFFFu, TextureFormat::RGBA8_UNORM, 4u);
    const auto fallbackBlack = MakeSolidTexture(graph, 0u, TextureFormat::RGBA16_FLOAT, 8u);
    radray::RDGBufferHandle materialBuffer{};
    uint32_t materialCount = 1u;
    if (frame.Scene && frame.Scene->Context().Materials) {
        materialBuffer = ImportBuffer(*frame.Scene->Context().Materials, graph.Graph);
        materialCount = frame.Scene->Context().MaterialCount;
    } else {
        materialBuffer = MakeDefaultMaterialBuffer(graph.Graph);
    }

    const shaders::TitanTileClassifyParams tileParams{canvas.Width, canvas.Height, {0u, 0u}};
    // Resolve exact effective viewport per claimed node, resetting to the full render target at every
    // original raster-pass boundary (matching RasterPassPlan::Record) while replaying in-pass SetViewport changes.
    std::pmr::vector<radray::Rect> nodeViewports(claimedWorldNodes.size(), area, &scratch);
    {
        const RasterPassPlan* activePass = nullptr;
        radray::Rect activeVp = area;
        for (size_t i = 0u; i < claimedWorldNodes.size(); ++i) {
            const auto& n = claimedWorldNodes[i];
            if (n.Pass != nullptr && n.Pass != activePass) {
                activePass = n.Pass;
                activeVp = area;
            }
            if (n.HasViewport) {
                activeVp = {n.Viewport.X, n.Viewport.Y,
                            n.Viewport.Width ? n.Viewport.Width : area.Width,
                            n.Viewport.Height ? n.Viewport.Height : area.Height};
            }
            nodeViewports[i] = activeVp;
        }
    }
    const auto sameRect = [](const radray::Rect& a, const radray::Rect& b) noexcept {
        return a.X == b.X && a.Y == b.Y && a.Width == b.Width && a.Height == b.Height;
    };
    const auto pushWithViewport = [&](std::pmr::vector<NodeRef>& dst, radray::Rect& curVp, size_t nodeIdx, const NodeRef& ref) {
        const radray::Rect vp = nodeViewports[nodeIdx];
        if (!sameRect(vp, curVp)) {
            dst.push_back({nullptr, nullptr, true, vp, UINT32_MAX});
            curVp = vp;
        }
        dst.push_back(ref);
    };

    bool ranOrderedForward = false;
    std::pmr::vector<NodeRef> preSplitCrumblingRefs(&scratch);
    std::pmr::vector<NodeRef> postSplitCrumblingRefs(&scratch);
    uint32_t crumblingDrawCount = 0u;
    if (canSeparateCrumblingAndTranslucent) {
        radray::Rect preCrumblingViewport = area;
        radray::Rect postCrumblingViewport = area;
        for (size_t i = 0u; i < claimedWorldNodes.size(); ++i) {
            const auto& n = claimedWorldNodes[i];
            if (relocateTimestampToPreCrumbling[i]) {
                preSplitCrumblingRefs.push_back({nullptr, nullptr, false, {}, n.TimestampIndex});
            } else if (IsCrumblingOverlayNode(n)) {
                if (i < split) {
                    pushWithViewport(preSplitCrumblingRefs, preCrumblingViewport, i, {nullptr, n.Draw, false, {}, UINT32_MAX});
                } else {
                    pushWithViewport(postSplitCrumblingRefs, postCrumblingViewport, i, {nullptr, n.Draw, false, {}, UINT32_MAX});
                }
                ++crumblingDrawCount;
            }
        }
    }

    if (!safeDeferredOrder) {
        // Mode 2 (canSeparateCrumblingAndTranslucent): preserve ordered forward execution for opaque draws only,
        // then run DeferredLighting -> Titan.CrumblingOverlay -> Titan.Translucent.
        // Mode 3 (!canSeparateCrumblingAndTranslucent): conservative full-order forward fallback interleaving
        // side effects strictly at pass boundaries so original resource versions and timestamp ordering hold.
        const size_t forwardNodeEnd = canSeparateCrumblingAndTranslucent ? split : claimedWorldNodes.size();
        const size_t forwardSideEffectEnd = canSeparateCrumblingAndTranslucent ? splitCmd : afterLastClaimed;
        std::pmr::vector<size_t> forwardNodeIndices(&scratch);
        forwardNodeIndices.reserve(forwardNodeEnd);
        for (size_t i = 0u; i < forwardNodeEnd; ++i) {
            const auto& n = claimedWorldNodes[i];
            if (n.HasViewport) continue;
            if (canSeparateCrumblingAndTranslucent && (IsCrumblingOverlayNode(n) || relocateTimestampToPreCrumbling[i])) {
                continue;
            }
            forwardNodeIndices.push_back(i);
        }
        size_t emittedCursor = canvas.First;
        size_t idx = 0u;
        while (idx < forwardNodeIndices.size()) {
            const size_t firstNodeIdx = forwardNodeIndices[idx];
            const size_t firstPassCmd = std::min(passCmds[firstNodeIdx], forwardSideEffectEnd);
            if (firstPassCmd > emittedCursor) {
                if (graph.EmitSideEffects && !graph.EmitSideEffects(emittedCursor, firstPassCmd)) return false;
                emittedCursor = firstPassCmd;
            }
            std::pmr::vector<NodeRef> batchRefs(&scratch);
            radray::Rect batchVp = area;
            while (idx < forwardNodeIndices.size()) {
                const size_t nodeIdx = forwardNodeIndices[idx];
                const size_t nPassCmd = std::min(passCmds[nodeIdx], forwardSideEffectEnd);
                if (nPassCmd > emittedCursor) {
                    if (graph.HasSideEffects && graph.HasSideEffects(emittedCursor, nPassCmd)) {
                        break;
                    }
                    emittedCursor = nPassCmd;
                }
                const auto& n = claimedWorldNodes[nodeIdx];
                if (n.TimestampIndex != UINT32_MAX) {
                    batchRefs.push_back({nullptr, nullptr, false, {}, n.TimestampIndex});
                } else {
                    pushWithViewport(batchRefs, batchVp, nodeIdx, {n.Terrain, n.Draw, false, {}, UINT32_MAX});
                }
                ++idx;
            }
            if (!batchRefs.empty()) {
                (void)AddGeometryPass(graph, "Titan.ForwardOrdered0A", batchRefs, preHdr0A, reactive, mainDepth, area, area, false, 0.0f);
            }
        }
        if (emittedCursor < forwardSideEffectEnd) {
            if (graph.EmitSideEffects && !graph.EmitSideEffects(emittedCursor, forwardSideEffectEnd)) return false;
        }
        ranOrderedForward = true;
    } else {
        if (graph.EmitSideEffects && !graph.EmitSideEffects(canvas.First, splitCmd)) return false;

        // Path 1: L3 TITAN_CLUSTER_SOA SOLID/CUTOUT -> R32_UINT VisBuffer + MainDepth.
        const uint32_t solidClusterCount = solidTerrain ? static_cast<uint32_t>(solidTerrain->TitanClusters().size()) : 0u;
        const uint32_t cutoutClusterCount = cutoutTerrain ? static_cast<uint32_t>(cutoutTerrain->TitanClusters().size()) : 0u;
        const uint64_t totalClusters64 = uint64_t{solidClusterCount} + uint64_t{cutoutClusterCount};
        if (totalClusters64 > UINT32_MAX) {
            RADRAY_ERR_LOG("TitanWorldPipeline: combined cluster count overflow ({} + {})", solidClusterCount, cutoutClusterCount);
            return false;
        }
        const uint32_t totalClusters = static_cast<uint32_t>(totalClusters64);
        radray::RDGBufferHandle combinedClusters{};
        if (totalClusters > 0u && frame.Scene) {
            const auto* rawScene = frame.Scene->RawScene();
            const bool solidExt = solidTerrain != nullptr && solidTerrain->IsExtendedColor();
            const bool cutoutExt = cutoutTerrain != nullptr && cutoutTerrain->IsExtendedColor();
            const auto currentPages = frame.Scene->TerrainPageBuffers();
            bool allFullyVisible = true;
            _pendingFrame.VisibleLayers.clear();
            if (rawScene != nullptr) {
                const auto sceneLayers = frame.Scene->Layers();
                _pendingFrame.VisibleLayers.reserve(sceneLayers.size());
                for (const auto& item : sceneLayers) {
                    if (!item.Section || !item.Layer) continue;
                    const auto& desc = *item.Layer;
                    if (desc.format != LUCIORA_TERRAIN_TITAN_CLUSTER_SOA) continue;
                    if (desc.layer == LUCIORA_SOLID && solidTerrain == nullptr) continue;
                    if (desc.layer == LUCIORA_CUTOUT && cutoutTerrain == nullptr) continue;
                    if (desc.layer != LUCIORA_SOLID && desc.layer != LUCIORA_CUTOUT) continue;
                    if (!frame.Scene->IsSectionFullyVisible(*item.Section)) {
                        allFullyVisible = false;
                    }
                    _pendingFrame.VisibleLayers.push_back({item.Section->section_id,
                                                           (static_cast<uint32_t>(desc.layer) << 8u) | (item.Mask & 0x7Fu)});
                }
            } else {
                allFullyVisible = false;
            }
            const bool pagesMatch = [&]() noexcept {
                if (currentPages.size() != _cachedVisiblePages.size()) return false;
                for (size_t i = 0u; i < currentPages.size(); ++i) {
                    const auto* buf = currentPages[i];
                    const VisiblePageKey key{
                        buf ? buf->Gpu.Get() : nullptr,
                        buf ? buf->Size : 0u,
                        (buf && buf->Gpu) ? buf->Gpu->GetDesc().Size : 0u};
                    if (key != _cachedVisiblePages[i]) return false;
                }
                return true;
            }();
            const uint64_t requiredBytes = totalClusters64 * sizeof(shaders::TitanClusterInstanceData);
            const DirtyJournalCursor sceneCursor = rawScene ? rawScene->CurrentDirtyCursor() : DirtyJournalCursor{};
            const bool visibleCacheHit =
                _hasCachedVisibleClusters &&
                allFullyVisible &&
                rawScene != nullptr &&
                sceneCursor == _cachedVisibleCursor &&
                solidClusterCount == _cachedVisibleSolidCount &&
                cutoutClusterCount == _cachedVisibleCutoutCount &&
                solidExt == _cachedVisibleSolidExtended &&
                cutoutExt == _cachedVisibleCutoutExtended &&
                _visibleClusterBuffer != nullptr &&
                _visibleClusterBuffer.Get() == _cachedVisibleBufferPtr &&
                _visibleClusterCapacity >= requiredBytes &&
                pagesMatch &&
                _pendingFrame.VisibleLayers.size() == _cachedVisibleLayers.size() &&
                std::equal(_pendingFrame.VisibleLayers.begin(), _pendingFrame.VisibleLayers.end(), _cachedVisibleLayers.begin());

            _pendingFrame.VisibleTouched = true;
            if (visibleCacheHit) {
                combinedClusters = graph.Graph.ImportPersistentOwned(_visibleClusterBuffer);
                _pendingFrame.VisibleCacheValid = true;
            } else {
                const radray::GpuBuffer* prevVisibleBuf = _visibleClusterBuffer.Get();
                if (!EnsurePersistentDeviceBuffer(
                        graph.Imports.Slot(),
                        graph.Luisa.Device(),
                        _visibleClusterBuffer,
                        _visibleClusterCapacity,
                        requiredBytes,
                        radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::Resource,
                        "TitanWorld.VisibleClusters")) {
                    return false;
                }
                _pendingFrame.VisibleBufferReallocated = (_visibleClusterBuffer.Get() != prevVisibleBuf);
                combinedClusters = graph.Graph.ImportPersistentOwned(_visibleClusterBuffer);
                struct VisibleClusterChunk {
                    std::span<const shaders::TitanClusterInstanceData> Solid;
                    std::span<const shaders::TitanClusterInstanceData> Cutout;
                    uint32_t StartCluster{};
                    uint32_t ClusterCount{};
                };
                const auto solidSpan = solidTerrain ? solidTerrain->TitanClusters() : std::span<const shaders::TitanClusterInstanceData>{};
                const auto cutoutSpan = cutoutTerrain ? cutoutTerrain->TitanClusters() : std::span<const shaders::TitanClusterInstanceData>{};
                constexpr uint32_t kChunkClusters = (2u << 20) / static_cast<uint32_t>(sizeof(shaders::TitanClusterInstanceData));
                for (uint32_t start = 0u; start < totalClusters; start += kChunkClusters) {
                    const uint32_t count = std::min(kChunkClusters, totalClusters - start);
                    const uint64_t dstOffset = uint64_t{start} * sizeof(shaders::TitanClusterInstanceData);
                    const uint64_t chunkBytes = uint64_t{count} * sizeof(shaders::TitanClusterInstanceData);
                    graph.Graph.UploadBuffer(
                        combinedClusters,
                        dstOffset,
                        radray::RDGUploadSource::Generated(
                            chunkBytes,
                            VisibleClusterChunk{solidSpan, cutoutSpan, start, count},
                            +[](const VisibleClusterChunk& chunk, radray::RDGUploadWriteContext& ctx) noexcept {
                                const uint64_t bytes = uint64_t{chunk.ClusterCount} * sizeof(shaders::TitanClusterInstanceData);
                                if (ctx.Bytes.size() < bytes) return false;
                                auto* dstBytes = ctx.Bytes.data();
                                const uint32_t solidEnd = static_cast<uint32_t>(chunk.Solid.size());
                                uint32_t written = 0u;
                                if (chunk.StartCluster < solidEnd) {
                                    const uint32_t solidTake = std::min(chunk.ClusterCount, solidEnd - chunk.StartCluster);
                                    for (uint32_t i = 0u; i < solidTake; ++i) {
                                        const uint32_t idx = chunk.StartCluster + i;
                                        shaders::TitanClusterInstanceData item = chunk.Solid[idx];
                                        item.ClusterIdPlusOne = idx + 1u;
                                        std::memcpy(dstBytes + size_t{written} * sizeof(item), &item, sizeof(item));
                                        ++written;
                                    }
                                }
                                if (written < chunk.ClusterCount) {
                                    const uint32_t cutoutStart = (chunk.StartCluster + written) - solidEnd;
                                    const uint32_t cutoutTake = chunk.ClusterCount - written;
                                    if (uint64_t{cutoutStart} + cutoutTake > chunk.Cutout.size()) return false;
                                    for (uint32_t i = 0u; i < cutoutTake; ++i) {
                                        const uint32_t globalIdx = chunk.StartCluster + written;
                                        shaders::TitanClusterInstanceData item = chunk.Cutout[cutoutStart + i];
                                        item.ClusterIdPlusOne = globalIdx + 1u;
                                        std::memcpy(dstBytes + size_t{written} * sizeof(item), &item, sizeof(item));
                                        ++written;
                                    }
                                }
                                return true;
                            }));
                }
                graph.Graph.MarkOutput(combinedClusters);
                _pendingFrame.VisibleUploaded = true;
                if (allFullyVisible && rawScene != nullptr) {
                    _pendingFrame.VisibleCacheValid = true;
                    _pendingFrame.VisibleSolidExtended = solidExt;
                    _pendingFrame.VisibleCutoutExtended = cutoutExt;
                    _pendingFrame.VisibleCursor = sceneCursor;
                    _pendingFrame.VisibleBufferPtr = _visibleClusterBuffer.Get();
                    _pendingFrame.VisibleSolidCount = solidClusterCount;
                    _pendingFrame.VisibleCutoutCount = cutoutClusterCount;
                    _pendingFrame.VisiblePages.clear();
                    _pendingFrame.VisiblePages.reserve(currentPages.size());
                    for (const auto* buf : currentPages) {
                        _pendingFrame.VisiblePages.push_back({buf ? buf->Gpu.Get() : nullptr,
                                                              buf ? buf->Size : 0u,
                                                              (buf && buf->Gpu) ? buf->Gpu->GetDesc().Size : 0u});
                    }
                }
            }
            TitanCullOutputs cullOut{};
            if (!_cull.CullMainFrustum(
                    graph, *frame.Scene, combinedClusters,
                    solidClusterCount, cutoutClusterCount,
                    canvas.Width, canvas.Height,
                    shaders::kTitanCullAllTwoPhase, cullOut)) {
                return false;
            }
            LuisaRasterProgram<shaders::TitanVisBufferCutoutSignature> cutoutProgram{};
            if (cutoutClusterCount > 0u) {
                const uint32_t cutoutFilter = cutoutTerrain ? cutoutTerrain->AtlasFilterMode() : 3u;
                cutoutProgram = graph.Luisa.Acquire(shaders::TitanVisBufferCutoutShaderDesc(cutoutFilter));
                if (!cutoutProgram) return false;
            }
            if (!cullOut.HasPhase2) {
                if (!AddVisBufferPass(
                        "Titan.VisBuffer",
                        graph, *frame.Scene, _visSolidProgram, cutoutProgram,
                        solidTerrain, cutoutTerrain, cullOut,
                        solidClusterCount, cutoutClusterCount, visBuffer, mainDepth, area)) {
                    return false;
                }
            } else {
                const auto visP1 = makeTarget(canvas.Width, canvas.Height, TextureFormat::R32_UINT, TextureUse::RenderTarget | TextureUse::Resource);
                const auto visP2 = makeTarget(canvas.Width, canvas.Height, TextureFormat::R32_UINT, TextureUse::RenderTarget | TextureUse::Resource);
                if (!AddVisBufferPass(
                        "Titan.VisBuffer",
                        graph, *frame.Scene, _visSolidProgram, cutoutProgram,
                        solidTerrain, cutoutTerrain, cullOut,
                        solidClusterCount, cutoutClusterCount, visP1, mainDepth, area,
                        radray::gpu::LoadAction::Clear)) {
                    return false;
                }
                radray::RDGTextureHandle earlyHiZ{};
                if (!_cull.BuildHiZ(graph, mainDepth, canvas.Width, canvas.Height, earlyHiZ)) {
                    return false;
                }
                TitanCullOutputs p2Out{};
                if (!_cull.CullPhase2(
                        graph, *frame.Scene, combinedClusters, cullOut, earlyHiZ,
                        solidClusterCount, cutoutClusterCount,
                        canvas.Width, canvas.Height,
                        shaders::kTitanCullAllTwoPhase, p2Out)) {
                    return false;
                }
                if (!AddVisBufferPass(
                        "Titan.VisBufferP2",
                        graph, *frame.Scene, _visSolidProgram, cutoutProgram,
                        solidTerrain, cutoutTerrain, p2Out,
                        solidClusterCount, cutoutClusterCount, visP2, mainDepth, area,
                        radray::gpu::LoadAction::Clear)) {
                    return false;
                }
                if (!_cull.MergePhase2VisBuffer(
                        graph, visP1, visP2, earlyHiZ, mainDepth, visBuffer,
                        canvas.Width, canvas.Height)) {
                    return false;
                }
            }
        }

        // Compute: Titan.VisBufferResolve MUST run before RigidGBuffer because it writes every terrain pixel where vis != 0.
        if (totalClusters > 0u && frame.Scene) {
            const ManagedTerrain* primaryTerrain = solidTerrain ? solidTerrain : cutoutTerrain;
            const uint32_t resolveFilter = primaryTerrain ? primaryTerrain->AtlasFilterMode() : 3u;
            auto resolveProgram = graph.Luisa.Acquire(shaders::TitanVisBufferResolveShaderDesc(resolveFilter));
            if (!resolveProgram) return false;
            const auto& ctx = frame.Scene->Context();
            const auto& view = frame.Scene->View();
            shaders::TitanVisResolveParams rp{};
            std::copy_n(view.projection, 16, rp.Projection);
            std::copy_n(view.view_rotation, 16, rp.ViewRotation);
            std::copy_n(view.projection, 16, rp.UnjitteredProjection);
            std::copy_n(view.projection, 16, rp.PrevUnjitteredProjection);
            std::copy_n(view.view_rotation, 16, rp.PrevViewRotation);
            std::copy_n(view.camera_block, 3, rp.CameraBlock);
            rp.ScreenWidth = canvas.Width;
            std::copy_n(view.camera_fraction, 3, rp.CameraFraction);
            rp.ScreenHeight = canvas.Height;
            rp.MaterialCount = materialCount;
            rp.AtlasPixelSize[0] = 1.0f / float(ctx.Block->Desc.Width);
            rp.AtlasPixelSize[1] = 1.0f / float(ctx.Block->Desc.Height);
            rp.CompanionFlags = (ctx.Normal ? 1u : 0u) |
                                (ctx.Specular ? 2u : 0u) |
                                (frame.Scene->RgssEnabled() ? 4u : 0u) |
                                (((solidTerrain && solidTerrain->IsExtendedColor()) || (cutoutTerrain && cutoutTerrain->IsExtendedColor())) ? 8u : 0u);
            if (frame.Scene->HasEnvironment()) {
                const auto& env = frame.Scene->Environment();
                std::copy_n(env.unjittered_projection, 16, rp.UnjitteredProjection);
                std::copy_n(env.prev_unjittered_projection, 16, rp.PrevUnjitteredProjection);
                std::copy_n(env.prev_view_rotation, 16, rp.PrevViewRotation);
                std::copy_n(env.prev_camera_delta, 3, rp.PrevCameraDelta);
                rp.HasTemporalHistory = env.has_temporal_history;
            }
            const auto blockAtlas = graph.Imports.Import(ctx.Block);
            const auto normalAtlas = CompanionOrFallback(graph, ctx.Normal, 0xFFFF8080u);
            const auto specularAtlas = CompanionOrFallback(graph, ctx.Specular, 0x000A00D9u);

            const auto atlasSampling = primaryTerrain ? primaryTerrain->AtlasSampling() : luciora_gpu_texture_sampling{};
            const uint32_t atlasAniso = std::max(1u, atlasSampling.max_anisotropy);
            const auto clampedMipRange = [&](const luciora_gpu_texture* tex) noexcept {
                if (!tex || atlasSampling.mip_count == 0u) return radray::gpu::SubresourceRange::AllSub();
                const uint32_t totalMips = std::max(1u, tex->Desc.MipLevels);
                const uint32_t baseMip = std::min(atlasSampling.base_mip, totalMips - 1u);
                const uint32_t mipCount = std::min(atlasSampling.mip_count, totalMips - baseMip);
                return radray::gpu::SubresourceRange{
                    .BaseArrayLayer = 0u,
                    .ArrayLayerCount = 1u,
                    .BaseMipLevel = baseMip,
                    .MipLevelCount = std::max(1u, mipCount),
                    .Aspects = radray::gpu::TextureAspect::Color};
            };
            const LuisaTextureInput blockIn{
                .Texture = blockAtlas,
                .View = {.Dim = TextureDimension::Dim2D,
                         .Range = clampedMipRange(ctx.Block),
                         .Usage = radray::gpu::TextureViewUsage::Resource},
                .MaxAnisotropy = atlasAniso};
            const LuisaTextureInput normalIn{
                .Texture = normalAtlas,
                .View = {.Dim = TextureDimension::Dim2D,
                         .Range = clampedMipRange(ctx.Normal),
                         .Usage = radray::gpu::TextureViewUsage::Resource},
                .MaxAnisotropy = atlasAniso};
            const LuisaTextureInput specularIn{
                .Texture = specularAtlas,
                .View = {.Dim = TextureDimension::Dim2D,
                         .Range = clampedMipRange(ctx.Specular),
                         .Usage = radray::gpu::TextureViewUsage::Resource},
                .MaxAnisotropy = atlasAniso};

            const auto pagesInput = frame.Scene->TerrainBindlessInput();
            const uint64_t activeClusterBytes = uint64_t{totalClusters} * sizeof(shaders::TitanClusterInstanceData);
            if (!AddLuisaComputePass(
                    graph.Graph,
                    "Titan.VisBufferResolve",
                    BindLuisaArgs(
                        resolveProgram, rp,
                        LuisaTextureInput{.Texture = visBuffer},
                        pagesInput,
                        LuisaBufferInput{.Buffer = combinedClusters, .Offset = 0u, .Size = activeClusterBytes},
                        LuisaBufferInput{.Buffer = materialBuffer},
                        blockIn,
                        normalIn,
                        specularIn,
                        LuisaTextureInput{.Texture = gbufferA},
                        LuisaTextureInput{.Texture = gbufferB},
                        LuisaTextureInput{.Texture = gbufferC},
                        LuisaTextureInput{.Texture = velocity},
                        LuisaTextureInput{.Texture = reactive}),
                    canvas.Width, canvas.Height, 1u)) {
                RADRAY_ERR_LOG("Failed building Titan.VisBufferResolve pass");
                return false;
            }
        }

        // Path 2: replaceable rigid entities -> Early-Z Direct G-Buffer + dynamic Velocity over resolved terrain G-Buffer.
        std::pmr::vector<bool> rigidHandled(&scratch);
        const TitanGBufferTargets gbTargets{
            .GBufferA = gbufferA,
            .GBufferB = gbufferB,
            .GBufferC = gbufferC,
            .Velocity = velocity,
            .Reactive = reactive,
            .MainDepth = mainDepth,
            .Materials = materialBuffer,
            .MaterialCount = materialCount,
            .FallbackWhite = fallbackWhite};
        if (!AddTitanRigidGBufferPass(graph, frame, opaqueWorldNodes, gbTargets, area, rigidHandled)) return false;

        // Path 3: remaining opaque non-VisBuffer / non-rigid vanilla draws -> sentinel Prelit0AColor,
        // then invalidate GBuffer/Velocity on every pixel where a 0A draw won visibility so occluded surfaces never bleed through.
        std::pmr::vector<NodeRef> prelit0ANodes(&scratch);
        radray::Rect prelitVp = area;
        bool hasPrelit0ADraws = false;
        for (size_t i = 0; i < split; ++i) {
            if (visHandled[i] || rigidHandled[i] || relocateTimestampToPreCrumbling[i]) continue;
            const auto& n = opaqueWorldNodes[i];
            if (n.HasViewport || IsCrumblingOverlayNode(n)) continue;
            if (n.TimestampIndex != UINT32_MAX) {
                prelit0ANodes.push_back({nullptr, nullptr, false, {}, n.TimestampIndex});
            } else {
                if (n.Terrain || n.Draw) hasPrelit0ADraws = true;
                pushWithViewport(prelit0ANodes, prelitVp, i, {n.Terrain, n.Draw, false, {}, UINT32_MAX});
            }
        }
        if (!prelit0ANodes.empty()) {
            if (hasPrelit0ADraws) {
                const auto prelit0AColor = makeTarget(canvas.Width, canvas.Height, TextureFormat::RGBA16_FLOAT, TextureUse::RenderTarget | TextureUse::Resource);
                graph.Graph.AddClearColor(prelit0AColor, radray::gpu::ColorClearValue{{0.0f, 0.0f, 0.0f, -1024.0f}}, radray::RDGAttachmentSlice{0, 0, 1});
                (void)AddGeometryPass(graph, "Titan.Prelit0A", prelit0ANodes, prelit0AColor, reactive, mainDepth, area, area, false, 0.0f);
                if (!AddLuisaComputePass(
                        graph.Graph,
                        "Titan.Resolve0AOwnership",
                        BindLuisaArgs(
                            _resolve0AProgram, tileParams,
                            LuisaTextureInput{.Texture = prelit0AColor},
                            LuisaTextureInput{.Texture = preHdr0A},
                            LuisaTextureInput{.Texture = gbufferA},
                            LuisaTextureInput{.Texture = gbufferB},
                            LuisaTextureInput{.Texture = gbufferC},
                            LuisaTextureInput{.Texture = velocity}),
                        canvas.Width, canvas.Height, 1u)) {
                    RADRAY_ERR_LOG("Failed building Titan.Resolve0AOwnership pass");
                    return false;
                }
            } else {
                (void)AddGeometryPass(graph, "Titan.Prelit0A", prelit0ANodes, preHdr0A, reactive, mainDepth, area, area, false, 0.0f);
            }
        }
    }

    // Build final conservative Reverse-Z min Hi-Z pyramid into persistent double-buffered history
    // and update the 360-degree Virtual Shadow Map after opaque depth writes complete.
    radray::RDGTextureHandle finalHiZ{};
    TitanHeightmapOutputs hmapOut{};
    TitanVsmOutputs vsmOut{};
    bool builtAo = false;
    if (!ranOrderedForward && frame.Scene) {
        if (!frame.Scene->WireframeEnabled()) {
            if (!_cull.BuildFinalHiZ(graph, mainDepth, canvas.Width, canvas.Height, finalHiZ)) {
                return false;
            }
            _pendingFrame.CullAction = HistoryAction::Commit;
            _pendingFrame.CullScene = frame.Scene;
            _pendingFrame.CullWidth = canvas.Width;
            _pendingFrame.CullHeight = canvas.Height;
        } else {
            _pendingFrame.CullAction = HistoryAction::Invalidate;
        }
        if (frame.Scene->HasResident360() && frame.Scene->BindlessEnabled() && heightmapEnabled) {
            if (!_heightmap.Build(graph, frame, TitanHeightmapSettings{}, hmapOut)) {
                return false;
            }
            _pendingFrame.HeightmapAction = HistoryAction::Commit;
        } else {
            _pendingFrame.HeightmapAction = HistoryAction::Invalidate;
        }
        if (_shadows) {
            if (!_vsm.Build(graph, frame, opaqueWorldNodes, mainDepth, canvas.Width, canvas.Height,
                            TitanVsmSettings{.CascadeCount = _vsmCascades}, vsmOut)) {
                return false;
            }
            _pendingFrame.VsmAction = HistoryAction::Commit;
        } else {
            _pendingFrame.VsmAction = HistoryAction::Invalidate;
        }
    } else {
        _pendingFrame.CullAction = HistoryAction::Invalidate;
        _pendingFrame.HeightmapAction = heightmapEnabled ? HistoryAction::KeepFrozen : HistoryAction::Invalidate;
        _pendingFrame.VsmAction = _shadows ? HistoryAction::KeepFrozen : HistoryAction::Invalidate;
    }

    const radray::RDGTextureViewDescriptor depthSrv{
        .Dim = TextureDimension::Dim2D,
        .Range = {.BaseArrayLayer = 0u, .ArrayLayerCount = 1u, .BaseMipLevel = 0u, .MipLevelCount = 1u, .Aspects = radray::gpu::TextureAspect::Depth},
        .Usage = radray::gpu::TextureViewUsage::Resource};

    // Compute: Titan.TileClassify (8x8 WaveActiveBitOr material bitmask).
    if (!AddLuisaComputePassFullWorkgroups(
            graph.Graph,
            "Titan.TileClassify",
            BindLuisaArgs(
                _tileClassifyProgram, tileParams,
                LuisaTextureInput{.Texture = gbufferC},
                LuisaTextureInput{.Texture = mainDepth, .View = depthSrv},
                LuisaTextureInput{.Texture = tileMask}),
            canvas.Width, canvas.Height, 1u)) {
        RADRAY_ERR_LOG("Failed building Titan.TileClassify pass");
        return false;
    }

    // Atmosphere: Turquin multi-scatter LUT + Hillaire 4-stage LUTs & 32^3 Aerial Perspective volume.
    TitanAtmosphereOutputs atmoOut{};
    if (!_atmosphere.Build(graph, frame, _atmosphereTurbidity, atmoOut)) {
        return false;
    }
    _pendingFrame.AtmosphereAction = HistoryAction::Commit;

    // CORTAO: 2D-hemisphere surflet ray-traced AO + LDS bilateral prefilter + temporal accumulator.
    TitanAoOutputs aoOut{};
    radray::RDGTextureHandle cortaoTex = fallbackWhite;
    if (!ranOrderedForward && _aoMode == AoMode::Cortao && !(frame.Scene && frame.Scene->WireframeEnabled())) {
        const uint32_t aoSamples = (_aoQuality == AoQuality::Low)    ? 8u
                                   : (_aoQuality == AoQuality::High) ? 16u
                                                                     : 12u;
        if (!_ao.Build(
                graph, frame, gbufferB, gbufferC, mainDepth, velocity,
                canvas.Width, canvas.Height, TitanAoSettings{.SampleCount = aoSamples, .RadiusM = _aoRadius}, aoOut)) {
            return false;
        }
        if (aoOut.Active && aoOut.Cortao.IsValid()) {
            cortaoTex = aoOut.Cortao;
            builtAo = true;
            _pendingFrame.AoAction = HistoryAction::Commit;
        } else {
            _pendingFrame.AoAction = HistoryAction::Invalidate;
        }
    } else {
        _pendingFrame.AoAction = HistoryAction::Invalidate;
    }

    // Compute: Titan.ShadowResolve (physical 0.53 deg VSM PCSS + contact + distant horizon shadows -> RG8_UNORM DirectShadowMask).
    radray::RDGTextureHandle directShadowMask = fallbackWhite;
    bool hasResolvedShadowMask = false;
    if (!ranOrderedForward && _shadows && frame.Scene &&
        (vsmOut.Active || (hmapOut.Active && _horizonShadows) || _contactShadows)) {
        radray::RDGTextureHandle resolvedMask{};
        const TitanShadowResolveSettings resolveSettings{
            .EnableVsm = vsmOut.Active,
            .EnablePcss = _pcss,
            .EnableContactShadows = _contactShadows,
            .EnableHorizonShadows = _horizonShadows && hmapOut.Active};
        if (!_vsm.ResolveScreenShadows(
                graph, frame, vsmOut, gbufferB, gbufferC, mainDepth, tileMask,
                canvas.Width, canvas.Height, resolveSettings, resolvedMask, hmapOut)) {
            return false;
        }
        if (resolvedMask.IsValid()) {
            directShadowMask = resolvedMask;
            hasResolvedShadowMask = true;
        }
    }

    // Compute: Titan.DeferredLighting (Slab PBR + real VSM/contact shadows + Sky/Sun/Moon/Stars + 3D Aerial Perspective -> HdrColor).
    shaders::TitanLightingParams lightParams{};
    lightParams.ScreenWidth = canvas.Width;
    lightParams.ScreenHeight = canvas.Height;
    lightParams.SunDir[1] = 1.0f;
    lightParams.SunIntensity = atmoOut.Params.SunIntensity;
    lightParams.MoonDir[1] = -1.0f;
    lightParams.MoonIntensity = atmoOut.Params.MoonIntensity;
    lightParams.Turbidity = atmoOut.Params.Turbidity;
    lightParams.AerialMaxDistM = atmoOut.AerialMaxDistM;
    lightParams.DimensionFlags = atmoOut.Params.DimensionFlags;
    lightParams.CameraMedium = atmoOut.Params.CameraMedium;
    lightParams.PlanetRadiusKm = atmoOut.Params.PlanetRadiusKm;
    lightParams.AtmosphereRadiusKm = atmoOut.Params.AtmosphereRadiusKm;
    lightParams.CameraAltitudeKm = atmoOut.Params.CameraAltitudeKm;
    lightParams.InvProj[0] = lightParams.InvProj[5] = lightParams.InvProj[10] = lightParams.InvProj[15] = 1.0f;
    lightParams.InvViewRot[0] = lightParams.InvViewRot[5] = lightParams.InvViewRot[10] = lightParams.InvViewRot[15] = 1.0f;
    if (vsmOut.Active) {
        const uint32_t outer = std::clamp(vsmOut.Params.CascadeCount, 1u, shaders::kTitanVsmMaxCascades) - 1u;
        const float outerPageSize = vsmOut.Params.CascadeBounds[outer * 4u + 0u];
        const float outerRadius = vsmOut.Params.CascadeBounds[outer * 4u + 2u];
        const float outerZOrigin = vsmOut.Params.CascadeBounds[outer * 4u + 3u];
        const float outerCenterX = (static_cast<float>(vsmOut.Params.CascadeOriginSnap[outer * 4u + 0u]) + 8.0f) * outerPageSize;
        const float outerCenterY = (static_cast<float>(vsmOut.Params.CascadeOriginSnap[outer * 4u + 1u]) + 8.0f) * outerPageSize;
        const auto& r = vsmOut.Params.LightRight;
        const auto& u = vsmOut.Params.LightUp;
        const auto& f = vsmOut.Params.LightForward;
        const auto& cam = vsmOut.Params.CameraRel;
        const float camLx = cam[0] * r[0] + cam[1] * r[1] + cam[2] * r[2];
        const float camLy = cam[0] * u[0] + cam[1] * u[1] + cam[2] * u[2];
        const float camLz = cam[0] * f[0] + cam[1] * f[1] + cam[2] * f[2];
        lightParams.VsmLightRight[0] = r[0];
        lightParams.VsmLightRight[1] = r[1];
        lightParams.VsmLightRight[2] = r[2];
        lightParams.VsmLightRight[3] = outerCenterX - camLx;
        lightParams.VsmLightUp[0] = u[0];
        lightParams.VsmLightUp[1] = u[1];
        lightParams.VsmLightUp[2] = u[2];
        lightParams.VsmLightUp[3] = outerCenterY - camLy;
        lightParams.VsmOuterRadius = outerRadius;
        lightParams.VsmFlags = (vsmOut.HasStatic360 ? 1u : 0u) |
                               (vsmOut.TrackingSun ? 2u : 0u) |
                               (vsmOut.TrackingMoon ? 4u : 0u) |
                               8u;
        lightParams.VsmCamRelZOrigin = outerZOrigin - camLz;
        lightParams.VsmZHalfExtent = vsmOut.Params.ZHalfExtent;
    } else if (hasResolvedShadowMask && frame.Scene && frame.Scene->HasEnvironment()) {
        float activeLightDir[3]{};
        bool trackingSun = false;
        bool trackingMoon = false;
        if (SelectTitanShadowLight(frame.Scene->Environment(), activeLightDir, trackingSun, trackingMoon)) {
            // Standalone horizon/contact shadow path: leave HasStatic360 (bit 0) clear so DeferredLighting
            // applies fallbackShadow = min(directShadow, skyVis) cleanly without VSM cascade fade.
            lightParams.VsmFlags = (trackingSun ? 2u : 0u) |
                                   (trackingMoon ? 4u : 0u) |
                                   8u;
        }
    }
    if (builtAo) {
        lightParams.VsmFlags |= shaders::kTitanLightingFlagHasCortao;
    }
    if (frame.Scene) {
        const auto& view = frame.Scene->View();
        (void)InvertMatrix4x4(view.projection, lightParams.InvProj);
        std::copy_n(view.inv_view_rotation, 16, lightParams.InvViewRot);
        if (frame.Scene->HasEnvironment()) {
            const auto& env = frame.Scene->Environment();
            lightParams.HasEnv = 1u;
            std::copy_n(env.sun_direction, 3, lightParams.SunDir);
            std::copy_n(env.moon_direction, 3, lightParams.MoonDir);
            std::copy_n(env.sky_base_color, 3, lightParams.SkyBaseColor);
            lightParams.RainLevel = env.rain_level;
            lightParams.ThunderLevel = env.thunder_level;
            lightParams.TimeSeconds = static_cast<float>(env.day_time % 24000) * 0.05f;
        }
    }
    const LuisaTextureInput aerialIn{
        .Texture = atmoOut.AerialPerspective3D,
        .View = {.Dim = TextureDimension::Dim3D,
                 .Range = radray::gpu::SubresourceRange::AllSub(),
                 .Usage = radray::gpu::TextureViewUsage::Resource}};
    if (!AddLuisaComputePass(
            graph.Graph,
            "Titan.DeferredLighting",
            BindLuisaArgs(
                _deferredLightingProgram, lightParams,
                LuisaTextureInput{.Texture = gbufferA},
                LuisaTextureInput{.Texture = gbufferB},
                LuisaTextureInput{.Texture = gbufferC},
                LuisaTextureInput{.Texture = mainDepth, .View = depthSrv},
                LuisaTextureInput{.Texture = tileMask},
                LuisaTextureInput{.Texture = preHdr0A},
                LuisaTextureInput{.Texture = atmoOut.TransmittanceLut},
                LuisaTextureInput{.Texture = atmoOut.SkyViewLut},
                LuisaTextureInput{.Texture = atmoOut.TurquinLut},
                aerialIn,
                LuisaTextureInput{.Texture = directShadowMask},
                LuisaTextureInput{.Texture = cortaoTex},
                LuisaTextureInput{.Texture = hdrColor}),
            canvas.Width, canvas.Height, 1u)) {
        RADRAY_ERR_LOG("Failed building Titan.DeferredLighting pass");
        return false;
    }

    const bool isOpaqueDepthDebugView =
        _debugView == DebugView::DirectShadow || _debugView == DebugView::VsmPages ||
        _debugView == DebugView::HeightClipmap || _debugView == DebugView::Cortao ||
        _debugView == DebugView::BentNormal;
    radray::RDGTextureHandle postOpaqueDepth = mainDepth;
    bool postOpaqueDepthIsColor = false;
    if (finalHiZ.IsValid()) {
        postOpaqueDepth = finalHiZ;
        postOpaqueDepthIsColor = true;
    } else if (canSeparateCrumblingAndTranslucent && !translucentWorldNodes.empty() && isOpaqueDepthDebugView) {
        if (!_cull.BuildOpaqueDepthSnapshot(graph, mainDepth, canvas.Width, canvas.Height, postOpaqueDepth)) {
            return false;
        }
        postOpaqueDepthIsColor = true;
    }

    // Dedicated physical block-breaking crack overlay + forward translucent overlay (ordered water/glass/particles).
    if (canSeparateCrumblingAndTranslucent) {
        if (!preSplitCrumblingRefs.empty()) {
            (void)AddGeometryPass(graph, "Titan.CrumblingOverlay", preSplitCrumblingRefs, hdrColor, reactive, mainDepth, area, area, false, 0.0f, true);
        }
        if (graph.EmitSideEffects && !graph.EmitSideEffects(splitCmd, afterLastClaimed)) return false;
        if (!postSplitCrumblingRefs.empty()) {
            (void)AddGeometryPass(graph, "Titan.CrumblingOverlay", postSplitCrumblingRefs, hdrColor, reactive, mainDepth, area, area, false, 0.0f, true);
        }
        if (!translucentWorldNodes.empty()) {
            std::pmr::vector<NodeRef> transRefs(&scratch);
            transRefs.reserve(translucentWorldNodes.size());
            radray::Rect transVp = area;
            for (size_t i = split; i < claimedWorldNodes.size(); ++i) {
                const auto& n = claimedWorldNodes[i];
                if (n.HasViewport || IsCrumblingOverlayNode(n)) continue;
                if (n.TimestampIndex != UINT32_MAX) {
                    transRefs.push_back({nullptr, nullptr, false, {}, n.TimestampIndex});
                } else {
                    pushWithViewport(transRefs, transVp, i, {n.Terrain, n.Draw, false, {}, UINT32_MAX});
                }
            }
            if (!transRefs.empty()) {
                (void)AddGeometryPass(graph, "Titan.Translucent", transRefs, hdrColor, reactive, mainDepth, area, area, false, 0.0f);
            }
        }
    }
    _pendingFrame.RanOrderedForward = ranOrderedForward;
    _pendingFrame.CrumblingOverlayDraws = canSeparateCrumblingAndTranslucent ? crumblingDrawCount : 0u;

    // Post-process: histogram auto-exposure, Dual-Filter physical bloom, 6 view transforms & 18 world AOVs.
    const bool wireframe = frame.Scene && frame.Scene->WireframeEnabled();
    const bool resetHistory = !frame.Scene || !frame.Scene->HasEnvironment() ||
                              frame.Scene->Environment().has_temporal_history == 0u ||
                              wireframe ||
                              (frame.Scene->RawScene() && frame.Scene->RawScene()->EpochChanged());
    const TitanPostSettings postSettings{
        .ViewTransform = static_cast<uint32_t>(_viewTransform),
        .DebugView = static_cast<uint32_t>(_debugView),
        .AutoExposure = _autoExposure,
        .ExposureEv = _exposureEv,
        .MinEv = _minEv,
        .MaxEv = _maxEv,
        .BloomStrength = _bloomStrength};
    TitanPostInputs postInputs{
        .HdrColor = hdrColor,
        .Mirror = mirror,
        .VisBuffer = visBuffer,
        .TileMask = tileMask,
        .GBufferA = gbufferA,
        .GBufferB = gbufferB,
        .GBufferC = gbufferC,
        .Velocity = velocity,
        .SkyViewLut = atmoOut.SkyViewLut,
        .TransmittanceLut = atmoOut.TransmittanceLut,
        .AerialPerspective3D = atmoOut.AerialPerspective3D,
        .MainDepth = postOpaqueDepth,
        .DirectShadowMask = directShadowMask,
        .HeightClipmap = hmapOut.Active ? hmapOut.Clipmap : fallbackBlack,
        .Cortao = cortaoTex,
        .VsmPageTable = vsmOut.Active ? vsmOut.PageTable : radray::RDGBufferHandle{},
        .VsmDirtyPageBitset = vsmOut.Active ? vsmOut.DirtyPageBitset : radray::RDGBufferHandle{},
        .FallbackWhite = fallbackWhite,
        .FallbackBlack = fallbackBlack,
        .Width = canvas.Width,
        .Height = canvas.Height,
        .ResetHistory = resetHistory,
        .MainDepthIsColor = postOpaqueDepthIsColor,
        .HasDirectShadow = hasResolvedShadowMask,
        .HasVsm = vsmOut.Active,
        .HasHeightmap = hmapOut.Active,
        .HasCortao = builtAo};
    std::copy_n(lightParams.InvProj, 16u, postInputs.InvProj);
    std::copy_n(lightParams.InvViewRot, 16u, postInputs.InvViewRot);
    if (vsmOut.Active) {
        std::copy_n(vsmOut.Params.LightRight, 3u, postInputs.VsmLightRight);
        std::copy_n(vsmOut.Params.LightUp, 3u, postInputs.VsmLightUp);
        std::copy_n(vsmOut.Params.LightForward, 3u, postInputs.VsmLightForward);
        std::copy_n(vsmOut.Params.CameraRel, 3u, postInputs.VsmCameraRel);
        postInputs.VsmCascadeCount = vsmOut.Params.CascadeCount;
        postInputs.VsmZHalfExtent = vsmOut.Params.ZHalfExtent;
        std::copy_n(vsmOut.Params.CascadeOriginSnap, 16u, postInputs.VsmCascadeOriginSnap);
        std::copy_n(vsmOut.Params.CascadeBounds, 16u, postInputs.VsmCascadeBounds);
    }
    if (hmapOut.Active) {
        std::copy_n(hmapOut.OriginCell, 4u, postInputs.HmapOriginCell);
        std::copy_n(hmapOut.AnchorBlock, 4u, postInputs.HmapAnchorBlock);
        std::copy_n(hmapOut.CameraRel, 4u, postInputs.HmapCameraRel);
    }
    if (!_postProcess.Build(graph, postSettings, postInputs)) {
        return false;
    }
    _pendingFrame.PostAction = wireframe ? HistoryAction::Invalidate : HistoryAction::Commit;
    if (canvas.Mirror && canvas.Mirror->Texture) {
        graph.Imports.NotifyTextureMutated(canvas.Mirror->Texture.Get());
    }

    graph.Graph.MarkOutput(mirror);
    if (canvas.Depth->Texture) graph.Graph.MarkOutput(mainDepth);
    graph.Display = {};
    const bool tailOk = (afterLastClaimed == frame.End) || graph.Emit(afterLastClaimed, frame.End);
    if (!tailOk) return false;
    setupSucceeded = true;
    return true;
}

}  // namespace luciora
