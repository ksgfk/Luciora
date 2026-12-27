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
    bool HasOverlay{};
    bool Cutout{};
    float AlphaCutoff{};
};

struct PreparedRigidEntry {
    radray::gpu::GraphicsPipelineState* Pso{};
    LuisaPreparedBinding Prepared{};
    std::array<radray::gpu::VertexBufferBinding, 1> VertexStreams{};
    radray::gpu::IndexBufferView IndexView{};
    uint32_t IndexCount{};
    uint32_t InstanceCount{};
};

struct RigidGBufferPassData {
    std::span<const RigidEntry> Entries;
    std::span<PreparedRigidEntry> Prepared;
    LuisaRasterProgram<compiler::TitanRigidGBufferSignature> OpaqueProgram;
    LuisaRasterProgram<compiler::TitanRigidGBufferSignature> CutoutProgram;
    LuisaGlobalAllocation OpaqueGlobals;
    LuisaGlobalAllocation CutoutGlobals;
    radray::RDGBufferHandle Instances;
    radray::RDGBufferHandle Indices;
    radray::RDGBufferHandle Materials;
    uint32_t MaterialCount{};
    radray::gpu::TextureFormat DepthFormat{};
    radray::Rect Area{};
    compiler::TitanRigidVertexParams VertexParams{};
    compiler::TitanRigidPixelParams PixelParams{};
};

}  // namespace

bool IsReplaceableRigidNode(const WorldNode& node) noexcept {
    constexpr uint32_t kRequired = LUCIORA_CAP_SHADER_REPLACEABLE | LUCIORA_CAP_VERTEX_POSITION_KNOWN;
    return node.ClaimedCanvas && node.Draw && node.Semantic == SemanticKind::Rigid &&
           node.AlphaMode < 2u && node.Draw->Instances() != nullptr &&
           (node.Capabilities & kRequired) == kRequired &&
           node.Draw->Instances()->Stride == sizeof(luciora_rigid_instance_desc);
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
    for (size_t i = 0; i < opaqueNodes.size(); ++i) {
        const auto& node = opaqueNodes[i];
        if (!IsReplaceableRigidNode(node)) continue;
        const auto* batch = node.Draw->Instances();
        if (!batch->Mesh || !batch->Count || !batch->IndexCount) continue;
        ImmediateDraw::TextureRouteInfo albedoInfo{};
        if (!node.Draw->FindTextureRoute(node.AtlasRoute, albedoInfo) || !albedoInfo.Texture) continue;
        ImmediateDraw::TextureRouteInfo overlayInfo{};
        const bool hasOverlay = node.Draw->FindTextureRoute(node.OverlayRoute, overlayInfo) && overlayInfo.Texture != nullptr;
        RigidEntry e{};
        e.Batch = node.Draw->Instances();
        e.MeshPage = graph.Graph.ImportPersistentOwned(radray::IntrusivePtr<radray::GpuBuffer>(e.Batch->Mesh));
        e.AlbedoRaw = albedoInfo.Texture;
        e.AlbedoSampling = albedoInfo.Sampling;
        e.Albedo = graph.Imports.ImportSample(*albedoInfo.Texture);
        if (hasOverlay) {
            e.OverlayRaw = overlayInfo.Texture;
            e.OverlaySampling = overlayInfo.Sampling;
            e.Overlay = graph.Imports.ImportSample(*overlayInfo.Texture);
            e.HasOverlay = true;
        } else {
            e.Overlay = targets.FallbackWhite;
        }
        e.Cutout = (node.AlphaMode == 1u);
        e.AlphaCutoff = node.AlphaCutoff;
        entries.push_back(e);
        outHandledFlags[i] = true;
    }
    if (entries.empty()) return true;

    auto opaqueProgram = graph.Luisa.Acquire(compiler::TitanRigidGBufferShaderDesc(false));
    auto cutoutProgram = graph.Luisa.Acquire(compiler::TitanRigidGBufferShaderDesc(true));
    if (!opaqueProgram || !cutoutProgram) {
        RADRAY_ERR_LOG("Failed acquiring Titan RigidGBuffer Luisa shaders");
        return false;
    }

    const uint32_t entryCount = static_cast<uint32_t>(entries.size());
    auto copied = FrameArray<RigidEntry>(memory, entryCount);
    std::copy(entries.begin(), entries.end(), copied.begin());
    auto prepared = FrameArray<PreparedRigidEntry>(memory, entryCount);

    const auto& view = frame.Scene->View();
    compiler::TitanRigidVertexParams vp{};
    std::copy_n(view.projection, 16, vp.Projection);
    std::copy_n(view.view_rotation, 16, vp.ViewRotation);
    compiler::TitanRigidPixelParams pp{};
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
    const auto opaqueGlobals = AllocateLuisaGlobalBuffer(graph.Graph, *opaqueProgram.Object(), entryCount);
    const auto cutoutGlobals = AllocateLuisaGlobalBuffer(graph.Graph, *cutoutProgram.Object(), entryCount);

    auto pass = graph.Graph.AddRasterPass(
        "Titan.RigidGBuffer",
        RigidGBufferPassData{
            copied, prepared, opaqueProgram, cutoutProgram,
            opaqueGlobals, cutoutGlobals,
            graph.Instances, frame.Scene->Indices(),
            targets.Materials, targets.MaterialCount,
            depthDesc.Format, area, vp, pp},
        +[](radray::RDGRasterPassBuilder& builder, RigidGBufferPassData& data) {
            using radray::gpu::BufferSyncState;
            using radray::gpu::PipelineStage;
            const auto vsPsStages = PipelineStage::VertexShader | PipelineStage::PixelShader;
            if (data.OpaqueGlobals.IsValid()) builder.ReadBuffer(data.OpaqueGlobals.Buffer, BufferSyncState::ShaderRead(vsPsStages));
            if (data.CutoutGlobals.IsValid()) builder.ReadBuffer(data.CutoutGlobals.Buffer, BufferSyncState::ShaderRead(vsPsStages));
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
            encoder.SetViewport({float(data.Area.X), float(data.Area.Y),
                                 float(data.Area.Width), float(data.Area.Height), 0.0f, 1.0f});
            encoder.SetScissor(data.Area);
            for (size_t i = 0; i < data.Prepared.size(); ++i) {
                const auto& p = data.Prepared[i];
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
            LuisaGraphicsKey key{};
            key.Primitive.Cull = radray::gpu::CullMode::None;
            key.ColorTargets.push_back(ColorTargetState::Default(TextureFormat::RGBA8_UNORM));
            key.ColorTargets.push_back(ColorTargetState::Default(TextureFormat::RGBA16_UINT));
            key.ColorTargets.push_back(ColorTargetState::Default(TextureFormat::RGBA16_UINT));
            key.ColorTargets.push_back(ColorTargetState::Default(TextureFormat::RG16_FLOAT));
            key.ColorTargets.push_back(ColorTargetState::Default(TextureFormat::R8_UNORM));
            key.DepthStencil = radray::gpu::DepthStencilState{
                .Format = data.DepthFormat,
                .DepthCompare = radray::gpu::CompareFunction::GreaterEqual};
            key.DepthStencil->DepthTestEnable = true;
            key.DepthStencil->DepthWriteEnable = true;
            key.VertexLayouts.push_back({0u, StaticGeometryRegistry::kModelVertexStride, VertexStepMode::Vertex});
            key.VertexAttributes.push_back({0u, 0u, "ATTR", 0u, VertexFormat::FLOAT32X3, 0u});
            key.VertexAttributes.push_back({0u, 20u, "ATTR", 1u, VertexFormat::SNORM8X4, 1u});
            key.VertexAttributes.push_back({0u, 12u, "ATTR", 4u, VertexFormat::FLOAT32X2, 4u});

            auto* opaquePso = data.OpaqueProgram.Graphics(key);
            auto* cutoutPso = data.CutoutProgram.Graphics(key);
            if (!opaquePso || !cutoutPso) return false;
            const auto indexView = FrameIndexView(ctx.ResolveBuffer(data.Indices));

            uint32_t opaqueSlot = 0u;
            uint32_t cutoutSlot = 0u;
            for (size_t i = 0; i < data.Entries.size(); ++i) {
                const auto& e = data.Entries[i];
                auto& outP = data.Prepared[i];
                outP = {};
                outP.Pso = e.Cutout ? cutoutPso : opaquePso;
                outP.IndexView = indexView;
                outP.IndexCount = e.Batch->IndexCount;
                outP.InstanceCount = e.Batch->Count;
                auto meshSlice = ctx.ResolveBuffer(e.MeshPage);
                meshSlice.Offset += e.Batch->MeshOffset;
                meshSlice.Size = e.Batch->MeshBytes;
                outP.VertexStreams[0] = {0u, FrameVertexView(meshSlice)};

                auto* albedoView = GetSamplingView(ctx, *e.AlbedoRaw, e.Albedo, e.AlbedoSampling);
                if (!albedoView) return false;
                const LuisaTextureInput albedoIn{.Texture = e.Albedo, .MaxAnisotropy = 1u, .ExplicitReadView = albedoView};
                LuisaTextureInput overlayIn{.Texture = e.Overlay};
                if (e.HasOverlay && e.OverlayRaw) {
                    auto* ovView = GetSamplingView(ctx, *e.OverlayRaw, e.Overlay, e.OverlaySampling);
                    if (!ovView) return false;
                    overlayIn.ExplicitReadView = ovView;
                }

                auto pp = data.PixelParams;
                pp.AlphaCutoff = e.AlphaCutoff;
                pp.CompanionFlags = (e.HasOverlay ? 1u : 0u) | (e.Cutout ? 6u : 0u);
                const LuisaBufferInput instIn{.Buffer = data.Instances, .Offset = e.Batch->InstanceOffset, .Size = e.Batch->InstanceBytes};
                const LuisaBufferInput matIn{.Buffer = data.Materials};
                if (e.Cutout) {
                    const auto args = BindLuisaArgs(data.CutoutProgram, data.VertexParams, instIn, pp, matIn, albedoIn, overlayIn);
                    if (!PrepareLuisaBinding(ctx, args, data.CutoutGlobals, cutoutSlot++, outP.Prepared)) return false;
                } else {
                    const auto args = BindLuisaArgs(data.OpaqueProgram, data.VertexParams, instIn, pp, matIn, albedoIn, overlayIn);
                    if (!PrepareLuisaBinding(ctx, args, data.OpaqueGlobals, opaqueSlot++, outP.Prepared)) return false;
                }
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
