#pragma once

#include "core/visible_scene.h"
#include "program/luisa_program.h"
#include "shader/titan_shadow_shaders.h"
#include "world/titan_heightmap.h"
#include "world/world_pipeline.h"

#include <radray/runtime/gpu_resource.h>

#include <cstdint>
#include <span>
#include <vector>

namespace luciora {

struct TitanVsmRigidInput {
    radray::GpuBuffer* Mesh{};
    uint64_t MeshOffset{};
    uint64_t MeshBytes{};
    uint64_t InstanceOffset{};
    uint64_t InstanceBytes{};
    uint32_t IndexCount{};
    uint32_t InstanceCount{};
    const luciora_gpu_texture* Albedo{};
    luciora_gpu_texture_sampling AlbedoSampling{};
    bool Cutout{};
    bool LinearFilter{};
    float AlphaCutoff{};
};

struct TitanVsmSettings {
    uint32_t CascadeCount{shaders::kTitanVsmMaxCascades};
    bool AllowReadback{false};
    bool ForceIndirectFallback{false};
};

struct TitanShadowResolveSettings {
    bool EnableVsm{true};
    bool EnablePcss{true};
    bool EnableContactShadows{true};
    bool EnableHorizonShadows{true};
    bool AllowReadback{false};
};

struct TitanVsmOutputs {
    radray::RDGTextureHandle StaticAtlas{};
    radray::RDGTextureHandle DynamicAtlas{};
    radray::RDGBufferHandle PageTable{};
    radray::RDGBufferHandle DirtyPageBitset{};
    radray::RDGBufferHandle CascadeParamsBuffer{};
    radray::RDGBufferHandle StatsBuffer{};
    shaders::TitanVsmParams Params{};
    float ActiveLightDir[3]{};
    bool TrackingSun{false};
    bool TrackingMoon{false};
    bool HasStatic360{false};
    bool Active{false};
};

[[nodiscard]] bool IsVsmReplaceableRigidNode(const WorldNode& node) noexcept;
[[nodiscard]] bool SelectTitanShadowLight(
    const luciora_environment_desc& env,
    float (&outDir)[3],
    bool& outTrackingSun,
    bool& outTrackingMoon) noexcept;

class TitanVsm final {
public:
    void Reset() noexcept;
    void InvalidateCache() noexcept;

    [[nodiscard]] bool Build(
        WorldGraph& graph,
        const CompiledWorldFrame& frame,
        std::span<const WorldNode> opaqueNodes,
        radray::RDGTextureHandle mainDepth,
        uint32_t width,
        uint32_t height,
        const TitanVsmSettings& settings,
        TitanVsmOutputs& out);

    [[nodiscard]] bool BuildForRigids(
        WorldGraph& graph,
        const CompiledWorldFrame& frame,
        std::span<const TitanVsmRigidInput> rigids,
        radray::RDGTextureHandle mainDepth,
        uint32_t width,
        uint32_t height,
        const TitanVsmSettings& settings,
        TitanVsmOutputs& out);

    [[nodiscard]] bool ResolveScreenShadows(
        WorldGraph& graph,
        const CompiledWorldFrame& frame,
        const TitanVsmOutputs& vsmOut,
        radray::RDGTextureHandle gbufferB,
        radray::RDGTextureHandle gbufferC,
        radray::RDGTextureHandle mainDepth,
        radray::RDGTextureHandle tileMask,
        uint32_t width,
        uint32_t height,
        const TitanShadowResolveSettings& settings,
        radray::RDGTextureHandle& outDirectShadowMask,
        const TitanHeightmapOutputs& hmapOut = {});

    // Advance cached cursor, quantized light direction, anchor, and frame index
    // only after RDG build/prepare/record/submit succeeds.
    void CommitState() noexcept;
    // Discard pending state on failure without corrupting previously committed GPU state.
    void RollbackState() noexcept;
    // Clear transient per-frame RDG handles while keeping static shadow caches frozen across 0B frames.
    void ClearTransientState() noexcept;

    [[nodiscard]] bool HasCommittedState() const noexcept;
    [[nodiscard]] uint64_t StaticClusterRebuildCount() const noexcept;
    [[nodiscard]] bool WasStaticClusterCacheHitThisFrame() const noexcept;
    [[nodiscard]] bool WasFullInvalidateThisFrame() const noexcept;
    [[nodiscard]] uint32_t LastReplayedDirtyBoxCount() const noexcept;
    [[nodiscard]] DirtyJournalCursor LastCommittedCursor() const noexcept;
    [[nodiscard]] uint64_t StaticClusterCapacity() const noexcept;
    [[nodiscard]] bool HasStaticAtlas() const noexcept;
    [[nodiscard]] uint32_t CommittedFrameCount() const noexcept;
    [[nodiscard]] radray::RDGBufferHandle LastStatsBuffer() const noexcept;

private:
    struct TerrainPageKey {
        const radray::GpuBuffer* Buffer{};
        uint64_t Size{};
        uint64_t Capacity{};

        friend bool operator==(const TerrainPageKey&, const TerrainPageKey&) = default;
    };

    struct StaticOriginRun {
        int32_t Origin[3]{};
        uint32_t Count{0u};
        bool Cutout{false};
    };

    struct CutoutStateKey {
        const radray::GpuTexture* Texture{};
        uint64_t WriteVersion{0u};
        uint32_t FilterMode{0u};
        uint32_t BaseMip{0u};
        uint32_t MipCount{1u};
        uint32_t MaxAnisotropy{1u};
        bool ExtendedColor{false};

        friend bool operator==(const CutoutStateKey&, const CutoutStateKey&) = default;
    };

    struct PendingState {
        bool Valid{false};
        bool InvalidateOnCommit{false};
        bool UploadedQuadIndices{false};
        bool HasStatic360{false};
        bool FullInvalidate{false};
        bool StaticClustersValid{false};
        bool StaticRebuilt{false};
        bool StaticCacheHit{false};
        bool StaticBufferReallocated{false};
        bool StaticExtendedColor{false};
        DirtyJournalCursor Cursor{};
        uint32_t DimensionFlags{0u};
        uint32_t ReplayedDirtyBoxCount{0u};
        int32_t AnchorBlock[3]{};
        int32_t QuantLightDir[3]{};
        int32_t ZSnapStep{0};
        uint32_t CascadeCount{0u};
        uint32_t NextFrameIndex{0u};
        CutoutStateKey CutoutState{};
        DirtyJournalCursor StaticCursor{};
        const radray::GpuBuffer* StaticClusterBufferPtr{};
        int32_t StaticMinBlock[3]{};
        int32_t StaticMaxBlock[3]{};
        uint32_t StaticSolidCount{0u};
        uint32_t StaticTotalCount{0u};
    };

    bool EnsurePrograms(LuisaShaderRuntime& luisa);
    bool EnsurePersistentResources(radray::gpu::Device& device, uint32_t maxTexture2DDim, bool allowReadback);

    radray::IntrusivePtr<radray::GpuTexture> _staticAtlas;
    radray::IntrusivePtr<radray::GpuBuffer> _pageTable;
    radray::IntrusivePtr<radray::GpuBuffer> _pageMeta;
    radray::IntrusivePtr<radray::GpuBuffer> _physMeta;
    radray::IntrusivePtr<radray::GpuBuffer> _quadIndices64;
    radray::IntrusivePtr<radray::GpuBuffer> _staticClusterBuffer;
    uint64_t _staticClusterCapacity{0u};
    uint32_t _staticAtlasDim{0u};
    uint32_t _staticPagesPerAxis{0u};
    uint32_t _staticPhysPageCount{0u};
    bool _allowReadback{false};
    bool _staticAtlasNeedsClear{true};
    bool _quadIndicesNeedUpload{true};

    bool _hasState{false};
    bool _cachedHasStatic360{false};
    DirtyJournalCursor _cachedDirtyCursor{};
    uint32_t _cachedDimensionFlags{0u};
    int32_t _anchorBlock[3]{};
    int32_t _cachedQuantLightDir[3]{};
    int32_t _cachedZSnapStep{0};
    uint32_t _cachedCascadeCount{0u};
    uint32_t _frameIndex{0u};
    CutoutStateKey _cachedCutoutState{};
    radray::RDGBufferHandle _lastStatsBuffer{};

    bool _hasCachedStaticClusters{false};
    bool _cachedStaticExtendedColor{false};
    DirtyJournalCursor _cachedStaticCursor{};
    const radray::GpuBuffer* _cachedStaticClusterBufferPtr{};
    int32_t _cachedStaticMinBlock[3]{};
    int32_t _cachedStaticMaxBlock[3]{};
    uint32_t _cachedStaticSolidCount{0u};
    uint32_t _cachedStaticTotalCount{0u};
    std::vector<TerrainPageKey> _cachedStaticPages;
    std::vector<TerrainPageKey> _pendingStaticPages;
    std::vector<StaticOriginRun> _cachedStaticRuns;
    std::vector<StaticOriginRun> _pendingStaticRuns;
    uint64_t _staticClusterRebuildCount{0u};
    bool _wasStaticClusterCacheHit{false};
    bool _wasFullInvalidateThisFrame{false};
    uint32_t _lastReplayedDirtyBoxCount{0u};
    PendingState _pending{};

    LuisaComputeProgram<shaders::TitanVsmInvalidateSignature> _invalidateProgram;
    LuisaComputeProgram<shaders::TitanVsmMarkPagesSignature> _markPagesProgram;
    LuisaComputeProgram<shaders::TitanVsmMarkRigidSignature> _markRigidProgram;
    LuisaComputeProgram<shaders::TitanVsmAllocSignature> _allocProgram;
    LuisaRasterProgram<shaders::TitanVsmClearSignature> _clearProgram;
    LuisaComputeProgram<shaders::TitanVsmCull360Signature> _cull360Program;
    LuisaComputeProgram<shaders::TitanVsmClampUintSignature> _clampUintProgram;
    LuisaComputeProgram<shaders::TitanVsmZeroIndirectSignature> _zeroIndirectProgram;
    LuisaRasterProgram<shaders::TitanVsmStaticSolidSignature> _staticSolidProgram;
    LuisaComputeProgram<shaders::TitanVsmCullDynamicSignature> _cullDynamicProgram;
    LuisaRasterProgram<shaders::TitanVsmDynamicSolidSignature> _dynamicSolidProgram;
    LuisaRasterProgram<shaders::TitanVsmDynamicCutoutSignature> _dynamicCutoutNearestProgram;
    LuisaRasterProgram<shaders::TitanVsmDynamicCutoutSignature> _dynamicCutoutLinearProgram;
    LuisaComputeProgram<shaders::TitanShadowResolveSignature> _shadowResolveProgram;
};

}  // namespace luciora
