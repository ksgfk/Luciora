#include "world/titan_rigid_gbuffer.h"

#include <algorithm>
#include <array>
#include <cstddef>

#include <radray/logger.h>

#include "abi/exception.h"
#include "geometry/static_geometry_registry.h"
#include "graph/frame_upload.h"
#include "pipeline/immediate_draw.h"
#include "pipeline/luisa_pass.h"
#include "program/luisa_program.h"
#include "shader/titan_pipeline_shaders.h"
#include "world/world_renderer.h"

namespace luciora {
namespace {

struct RigidEntry {
    const InstanceBatch* Batch{};
    radray::RDGBufferHandle MeshPage{};
    radray::RDGTextureHandle Albedo{};
    radray::RDGTextureHandle Overlay{};
    const luciora_gpu_texture* AlbedoRaw{};
    const luciora_gpu_texture* OverlayRaw{};
    luciora_gpu_texture_sampling AlbedoSampling{};
    luciora_gpu_texture_sampling OverlaySampling{};
    radray::Rect Viewport{};
    radray::Rect Scissor{};
    radray::gpu::CullMode Cull{radray::gpu::CullMode::Back};
    radray::gpu::FrontFace FrontFace{radray::gpu::FrontFace::CCW};
    bool HasOverlay{};
    bool Cutout{};
    bool LinearFilter{};
    float AlphaCutoff{};
};

struct PreparedRigidEntry {
    radray::gpu::GraphicsPipelineState* Pso{};
    LuisaPreparedBinding Prepared{};
    std::array<radray::gpu::VertexBufferBinding, 1> VertexStreams{};
    radray::gpu::IndexBufferView IndexView{};
    radray::Rect Viewport{};
    radray::Rect Scissor{};
    uint32_t IndexCount{};
    uint32_t InstanceCount{};
};

struct RigidGBufferPassData {
    std::span<const RigidEntry> Entries;
    std::span<PreparedRigidEntry> Prepared;
    std::array<LuisaRasterProgram<shaders::TitanRigidGBufferSignature>, 4> Programs;
    std::array<LuisaGlobalAllocation, 4> Globals;
    radray::RDGBufferHandle Instances;
    radray::RDGBufferHandle Indices;
    radray::RDGBufferHandle Materials;
    uint32_t MaterialCount{};
    radray::gpu::TextureFormat DepthFormat{};
    radray::Rect Area{};
    shaders::TitanRigidVertexParams VertexParams{};
    shaders::TitanRigidPixelParams PixelParams{};
};

constexpr size_t RigidVariantIndex(bool cutout, bool linear) noexcept {
    return (cutout ? 2u : 0u) + (linear ? 1u : 0u);
}

}  // namespace

bool IsReplaceableRigidNode(const WorldNode& node) noexcept {
    constexpr uint32_t kRequired = LUCIORA_CAP_SHADER_REPLACEABLE | LUCIORA_CAP_VERTEX_POSITION_KNOWN;
    if (!node.ClaimedCanvas || node.Domain != LUCIORA_WORLD_LIT || !node.Draw ||
        node.Semantic != SemanticKind::Rigid || node.AlphaMode >= 2u ||
        node.Draw->Instances() == nullptr || (node.Capabilities & kRequired) != kRequired ||
        node.Draw->Instances()->Stride != sizeof(luciora_rigid_instance_desc)) {
        return false;
    }
    const auto* st = node.Draw->PipelineState();
    if (!st || st->Points ||
        st->Primitive.Topology != radray::gpu::PrimitiveTopology::TriangleList ||
        st->Primitive.Poly != radray::gpu::PolygonMode::Fill ||
        st->Colors.empty() || st->Colors[0].Blend.has_value() ||
        (st->Colors[0].WriteMask & radray::gpu::ColorWrite::All) != radray::gpu::ColorWrite::All ||
        !st->Depth.has_value() || !st->Depth->DepthTestEnable || !st->Depth->DepthWriteEnable ||
        st->Depth->DepthCompare != radray::gpu::CompareFunction::GreaterEqual ||
        st->Depth->Stencil.has_value() ||
        st->Depth->DepthBias.Constant != 0 || st->Depth->DepthBias.SlopScale != 0.0f || st->Depth->DepthBias.Clamp != 0.0f) {
        return false;
    }
    return true;
}

bool AddTitanRigidGBufferPass(
    WorldGraph& graph,
    const CompiledWorldFrame& frame,
    std::span<const WorldNode> opaqueNodes,
    const TitanGBufferTargets& targets,
    radray::Rect area,
    std::pmr::vector<bool>& outHandledFlags) {
    outHandledFlags.assign(opaqueNodes.size(), false);
    if (!frame.Scene || !frame.Scene->Indices().IsValid() || !graph.Instances.IsValid()) return true;

    auto& memory = graph.Imports.Slot().GetMemoryResource();
    auto& scratch = graph.Imports.Slot().GetScratchMemoryResource();
    std::pmr::vector<RigidEntry> entries(&scratch);
    std::array<uint32_t, 4> variantCounts{};
    const RasterPassPlan* activePass = nullptr;
    radray::Rect activeViewport = area;

    for (size_t i = 0; i < opaqueNodes.size(); ++i) {
        const auto& node = opaqueNodes[i];
        if (node.Pass != nullptr && node.Pass != activePass) {
            activePass = node.Pass;
            activeViewport = area;
        }
        if (node.HasViewport) {
            activeViewport = {node.Viewport.X, node.Viewport.Y,
                              node.Viewport.Width ? node.Viewport.Width : area.Width,
                              node.Viewport.Height ? node.Viewport.Height : area.Height};
            continue;
        }
        if (!IsReplaceableRigidNode(node)) continue;
        const auto* batch = node.Draw->Instances();
        if (!batch->Mesh || !batch->Count || !batch->IndexCount) continue;
        ImmediateDraw::TextureRouteInfo albedoInfo{};
        if (!node.Draw->FindTextureRoute(node.AtlasRoute, albedoInfo) || !albedoInfo.Texture) continue;
        ImmediateDraw::TextureRouteInfo overlayInfo{};
        const bool hasOverlay = node.Draw->FindTextureRoute(node.OverlayRoute, overlayInfo) && overlayInfo.Texture != nullptr;
        const auto* st = node.Draw->PipelineState();

        RigidEntry e{};
        e.Batch = batch;
        e.MeshPage = graph.Graph.ImportPersistentOwned(radray::IntrusivePtr<radray::GpuBuffer>(batch->Mesh));
        e.AlbedoRaw = albedoInfo.Texture;
        e.AlbedoSampling = albedoInfo.Sampling;
        e.Albedo = graph.Imports.Import(albedoInfo.Texture);
        if (hasOverlay) {
            e.OverlayRaw = overlayInfo.Texture;
            e.OverlaySampling = overlayInfo.Sampling;
            e.Overlay = graph.Imports.Import(overlayInfo.Texture);
            e.HasOverlay = true;
        } else {
            e.Overlay = targets.FallbackWhite;
        }
        e.Viewport = activeViewport;
        e.Scissor = node.Draw->Scissor();
        e.Cull = st->Primitive.Cull;
        e.FrontFace = st->Primitive.FaceClockwise;
        e.Cutout = (node.AlphaMode == 1u);
        e.LinearFilter = (albedoInfo.Format & 12u) != 0u;
        e.AlphaCutoff = node.AlphaCutoff;
        ++variantCounts[RigidVariantIndex(e.Cutout, e.LinearFilter)];
        entries.push_back(e);
        outHandledFlags[i] = true;
    }
    if (entries.empty()) return true;

    std::array<LuisaRasterProgram<shaders::TitanRigidGBufferSignature>, 4> programs{};
    std::array<LuisaGlobalAllocation, 4> globals{};
    for (size_t v = 0; v < 4u; ++v) {
        if (!variantCounts[v]) continue;
        const bool cutout = (v & 2u) != 0u;
        const bool linear = (v & 1u) != 0u;
        programs[v] = graph.Luisa.Acquire(shaders::TitanRigidGBufferShaderDesc(cutout, linear));
        if (!programs[v]) {
            RADRAY_ERR_LOG("Failed acquiring Titan RigidGBuffer Luisa shader variant {}", v);
            return false;
        }
        globals[v] = AllocateLuisaGlobalBuffer(graph.Graph, *programs[v].Object(), variantCounts[v]);
    }

    const uint32_t entryCount = static_cast<uint32_t>(entries.size());
    auto copied = FrameArray<RigidEntry>(memory, entryCount);
    std::copy(entries.begin(), entries.end(), copied.begin());
    auto prepared = FrameArray<PreparedRigidEntry>(memory, entryCount);

    const auto& view = frame.Scene->View();
    shaders::TitanRigidVertexParams vp{};
    std::copy_n(view.projection, 16, vp.Projection);
    std::copy_n(view.view_rotation, 16, vp.ViewRotation);
    shaders::TitanRigidPixelParams pp{};
    std::copy_n(view.view_rotation, 16, pp.ViewRotation);
    std::copy_n(view.projection, 16, pp.UnjitteredProjection);
    std::copy_n(view.projection, 16, pp.PrevUnjitteredProjection);
    std::copy_n(view.view_rotation, 16, pp.PrevViewRotation);
    pp.MaterialCount = targets.MaterialCount;
    if (frame.Scene->HasEnvironment()) {
        const auto& env = frame.Scene->Environment();
        std::copy_n(env.prev_camera_delta, 3, vp.PrevCameraDelta);
        std::copy_n(env.unjittered_projection, 16, pp.UnjitteredProjection);
        std::copy_n(env.prev_unjittered_projection, 16, pp.PrevUnjitteredProjection);
        std::copy_n(env.prev_view_rotation, 16, pp.PrevViewRotation);
        pp.HasTemporalHistory = env.has_temporal_history;
    }

    const auto depthDesc = *graph.Graph.GetTextureDescriptor(targets.MainDepth);

    auto pass = graph.Graph.AddRasterPass(
        "Titan.RigidGBuffer",
        RigidGBufferPassData{
            copied, prepared, programs, globals,
            graph.Instances, frame.Scene->Indices(),
            targets.Materials, targets.MaterialCount,
            depthDesc.Format, area, vp, pp},
        +[](radray::RDGRasterPassBuilder& builder, RigidGBufferPassData& data) {
            using radray::gpu::BufferSyncState;
            using radray::gpu::PipelineStage;
            const auto vsPsStages = PipelineStage::VertexShader | PipelineStage::PixelShader;
            for (const auto& g : data.Globals) {
                if (g.IsValid()) builder.ReadBuffer(g.Buffer, BufferSyncState::ShaderRead(vsPsStages));
            }
            builder.ReadBuffer(data.Instances, BufferSyncState::ShaderRead(vsPsStages));
            builder.ReadBuffer(data.Indices, BufferSyncState::Index());
            builder.ReadBuffer(data.Materials, BufferSyncState::ShaderRead(vsPsStages));
            for (const auto& e : data.Entries) {
                builder.ReadBuffer(e.MeshPage, BufferSyncState::Vertex());
                builder.ReadTexture(e.Albedo, radray::gpu::SubresourceRange::AllSub(), radray::gpu::TextureSyncState::ShaderRead(vsPsStages));
                builder.ReadTexture(e.Overlay, radray::gpu::SubresourceRange::AllSub(), radray::gpu::TextureSyncState::ShaderRead(vsPsStages));
            }
        },
        +[](const RigidGBufferPassData& data, radray::RDGRasterPassContext& ctx) noexcept {
            auto& encoder = ctx.GetEncoder();
            for (size_t i = 0; i < data.Prepared.size(); ++i) {
                const auto& p = data.Prepared[i];
                encoder.SetViewport({float(p.Viewport.X), float(p.Viewport.Y),
                                     float(p.Viewport.Width), float(p.Viewport.Height), 0.0f, 1.0f});
                encoder.SetScissor(p.Scissor);
                encoder.BindGraphicsPipelineState(p.Pso);
                if (!BindPreparedLuisa(encoder, p.Prepared)) return false;
                encoder.BindVertexBuffers(p.VertexStreams);
                encoder.BindIndexBuffer(p.IndexView);
                encoder.DrawIndexed(p.IndexCount, p.InstanceCount, 0u, 0, 0u);
            }
            return encoder.IsValid();
        },
        +[](RigidGBufferPassData& data, radray::RDGPrepareContext& ctx) noexcept {
            try {
                using radray::gpu::ColorTargetState;
                using radray::gpu::TextureFormat;
                using radray::gpu::VertexFormat;
                using radray::gpu::VertexStepMode;
                LuisaGraphicsKey baseKey{};
                baseKey.ColorTargets.push_back(ColorTargetState::Default(TextureFormat::RGBA8_UNORM));
                baseKey.ColorTargets.push_back(ColorTargetState::Default(TextureFormat::RGBA16_UINT));
                baseKey.ColorTargets.push_back(ColorTargetState::Default(TextureFormat::RGBA16_UINT));
                baseKey.ColorTargets.push_back(ColorTargetState::Default(TextureFormat::RG16_FLOAT));
                baseKey.ColorTargets.push_back(ColorTargetState::Default(TextureFormat::R8_UNORM));
                baseKey.DepthStencil = radray::gpu::DepthStencilState{
                    .Format = data.DepthFormat,
                    .DepthCompare = radray::gpu::CompareFunction::GreaterEqual};
                baseKey.DepthStencil->DepthTestEnable = true;
                baseKey.DepthStencil->DepthWriteEnable = true;
                baseKey.VertexLayouts.push_back({0u, StaticGeometryRegistry::kModelVertexStride, VertexStepMode::Vertex});
                baseKey.VertexAttributes.push_back({0u, 0u, "ATTR", 0u, VertexFormat::FLOAT32X3, 0u});
                baseKey.VertexAttributes.push_back({0u, 20u, "ATTR", 1u, VertexFormat::SNORM8X4, 1u});
                baseKey.VertexAttributes.push_back({0u, 12u, "ATTR", 4u, VertexFormat::FLOAT32X2, 4u});

                const auto indexView = FrameIndexView(ctx.ResolveBuffer(data.Indices));
                std::array<uint32_t, 4> variantSlots{};
                for (size_t i = 0; i < data.Entries.size(); ++i) {
                    const auto& e = data.Entries[i];
                    const size_t v = RigidVariantIndex(e.Cutout, e.LinearFilter);
                    LuisaGraphicsKey key = baseKey;
                    key.Primitive.Cull = e.Cull;
                    key.Primitive.FaceClockwise = e.FrontFace;
                    auto* pso = data.Programs[v].Graphics(key);
                    if (!pso) return false;

                    auto& outP = data.Prepared[i];
                    outP = {};
                    outP.Pso = pso;
                    outP.IndexView = indexView;
                    outP.Viewport = e.Viewport;
                    outP.Scissor = e.Scissor;
                    outP.IndexCount = e.Batch->IndexCount;
                    outP.InstanceCount = e.Batch->Count;
                    auto meshSlice = ctx.ResolveBuffer(e.MeshPage);
                    meshSlice.Offset += e.Batch->MeshOffset;
                    meshSlice.Size = e.Batch->MeshBytes;
                    outP.VertexStreams[0] = {0u, FrameVertexView(meshSlice)};

                    auto* albedoView = GetSamplingView(ctx, *e.AlbedoRaw, e.Albedo, e.AlbedoSampling);
                    if (!albedoView) return false;
                    const LuisaTextureInput albedoIn{
                        .Texture = e.Albedo,
                        .MaxAnisotropy = std::max(1u, e.AlbedoSampling.max_anisotropy),
                        .ExplicitReadView = albedoView};
                    LuisaTextureInput overlayIn{.Texture = e.Overlay};
                    if (e.HasOverlay && e.OverlayRaw) {
                        auto* ovView = GetSamplingView(ctx, *e.OverlayRaw, e.Overlay, e.OverlaySampling);
                        if (!ovView) return false;
                        overlayIn.ExplicitReadView = ovView;
                    }

                    auto pp = data.PixelParams;
                    pp.AlphaCutoff = e.AlphaCutoff;
                    pp.CompanionFlags = (e.HasOverlay ? 1u : 0u) |
                                        (e.Cutout ? 6u : 0u) |
                                        (e.Cull == radray::gpu::CullMode::None ? 8u : 0u);
                    const LuisaBufferInput instIn{.Buffer = data.Instances, .Offset = e.Batch->InstanceOffset, .Size = e.Batch->InstanceBytes};
                    const LuisaBufferInput matIn{.Buffer = data.Materials};
                    const auto args = BindLuisaArgs(data.Programs[v], data.VertexParams, instIn, pp, matIn, albedoIn, overlayIn);
                    if (!PrepareLuisaBinding(ctx, args, data.Globals[v], variantSlots[v]++, outP.Prepared)) return false;
                }
                return true;
            } catch (...) {
                AbortUnexpectedException("TitanRigidGBuffer::Prepare");
            }
        });

    pass.SetRenderArea(area);
    pass.WriteColor(0, targets.GBufferA, radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store);
    pass.WriteColor(1, targets.GBufferB, radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store);
    pass.WriteColor(2, targets.GBufferC, radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store);
    pass.WriteColor(3, targets.Velocity, radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store);
    pass.WriteColor(4, targets.Reactive, radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store);
    const auto depthAspects = radray::gpu::GetTextureFormatAspects(depthDesc.Format);
    pass.SetDepthStencil(
        targets.MainDepth,
        radray::gpu::TextureSyncState::DepthStencilWrite(),
        radray::gpu::LoadAction::Load,
        radray::gpu::StoreAction::Store,
        depthAspects & radray::gpu::TextureAspect::Stencil ? radray::gpu::LoadAction::Load : radray::gpu::LoadAction::DontCare,
        depthAspects & radray::gpu::TextureAspect::Stencil ? radray::gpu::StoreAction::Store : radray::gpu::StoreAction::Discard,
        {0.0f, 0u});
    return true;
}

}  // namespace luciora
