#pragma once

#include "program/luisa_program.h"
#include "shader/titan_cull_shaders.h"
#include "world/world_pipeline.h"

#include <radray/runtime/gpu_resource.h>

#include <array>
#include <cstdint>

namespace luciora {

class WorldRenderer;

struct TitanCullOutputs {
    radray::RDGBufferHandle SurvivingClusters{};
    radray::RDGBufferHandle IndirectArgs{};
    radray::RDGBufferHandle IndirectCounts{};
    radray::RDGBufferHandle Phase2Queue{};
    bool UseIndirectCount{false};
    bool HasPhase2{false};
};

class TitanCull final {
public:
    void Reset() noexcept;
    void InvalidateHistory() noexcept;

    [[nodiscard]] bool CanUsePrevHiZ(const WorldRenderer& scene, uint32_t width, uint32_t height) const noexcept;

    [[nodiscard]] bool CullMainFrustum(
        WorldGraph& graph,
        const WorldRenderer& scene,
        radray::RDGBufferHandle candidateClusters,
        uint32_t solidCandidateCount,
        uint32_t cutoutCandidateCount,
        uint32_t width,
        uint32_t height,
        uint32_t cullFlags,
        TitanCullOutputs& out,
        bool allowReadback = false,
        bool forceIndirectFallback = false);

    [[nodiscard]] bool CullPhase2(
        WorldGraph& graph,
        const WorldRenderer& scene,
        radray::RDGBufferHandle candidateClusters,
        const TitanCullOutputs& phase1,
        radray::RDGTextureHandle earlyHiZ,
        uint32_t solidCandidateCount,
        uint32_t cutoutCandidateCount,
        uint32_t width,
        uint32_t height,
        uint32_t cullFlags,
        TitanCullOutputs& out,
        bool allowReadback = false,
        bool forceIndirectFallback = false);

    // Resolves Phase 1 and Phase 2 VisBuffer winners into dstVisBuffer so equal-depth coplanar overlaps
    // across phases match exact single-phase candidate draw order (lexicographic max of (depth, PackedVis)).
    [[nodiscard]] bool MergePhase2VisBuffer(
        WorldGraph& graph,
        radray::RDGTextureHandle visP1,
        radray::RDGTextureHandle visP2,
        radray::RDGTextureHandle earlyHiZ,
        radray::RDGTextureHandle mainDepth,
        radray::RDGTextureHandle dstVisBuffer,
        uint32_t width,
        uint32_t height);

    // Builds transient R32_FLOAT conservative min Hi-Z pyramid (e.g. EarlyHiZ between Phase 1 and Phase 2).
    [[nodiscard]] bool BuildHiZ(
        WorldGraph& graph,
        radray::RDGTextureHandle mainDepth,
        uint32_t width,
        uint32_t height,
        radray::RDGTextureHandle& outHiZ,
        bool allowReadback = false);

    // Captures a 1-mip R32_FLOAT snapshot of post-opaque mainDepth when BuildFinalHiZ was skipped (e.g. wireframe).
    [[nodiscard]] bool BuildOpaqueDepthSnapshot(
        WorldGraph& graph,
        radray::RDGTextureHandle mainDepth,
        uint32_t width,
        uint32_t height,
        radray::RDGTextureHandle& outDepth);

    // Builds final R32_FLOAT conservative min Hi-Z pyramid into the double-buffered persistent history slot
    // and marks it as an RDG output so RDG never culls it. Call CommitHistory after SetupGraph succeeds.
    [[nodiscard]] bool BuildFinalHiZ(
        WorldGraph& graph,
        radray::RDGTextureHandle mainDepth,
        uint32_t width,
        uint32_t height,
        radray::RDGTextureHandle& outHiZ,
        bool allowReadback = false);

    void CommitHistory(const WorldRenderer& scene, uint32_t width, uint32_t height) noexcept;

    [[nodiscard]] static uint32_t ComputeHiZMipLevels(uint32_t width, uint32_t height) noexcept;

private:
    bool EnsurePrograms(LuisaShaderRuntime& luisa);
    bool EnsureHistoryTextures(radray::gpu::Device& device, uint32_t width, uint32_t height, bool allowReadback);
    bool RecordHiZPasses(
        WorldGraph& graph,
        radray::RDGTextureHandle mainDepth,
        radray::RDGTextureHandle dstHiZ,
        uint32_t width,
        uint32_t height,
        uint32_t mipLevels,
        const char* mip0Name,
        const char* mipName);
    bool RecordPrefixScanAndScatter(
        WorldGraph& graph,
        radray::RDGBufferHandle candidateClusters,
        uint64_t candidateBytes,
        radray::RDGBufferHandle decisionBuf,
        radray::RDGBufferHandle blockSums,
        radray::RDGBufferHandle inPhase2Queue,
        radray::RDGBufferHandle outClusters,
        radray::RDGBufferHandle outIndirect,
        radray::RDGBufferHandle outCounts,
        radray::RDGBufferHandle outPhase2Queue,
        uint32_t totalCandidates,
        uint32_t solidCandidateCount,
        bool isPhase2,
        bool useIndirectCount);

    std::array<radray::IntrusivePtr<radray::GpuTexture>, 2> _hiZHistory{};
    uint32_t _historyWidth{0u};
    uint32_t _historyHeight{0u};
    uint32_t _historyMipLevels{0u};
    uint32_t _historyWriteSlot{0u};
    bool _historyAllowReadback{false};
    bool _hasValidHistory{false};
    uint64_t _historyEpoch{0u};
    float _prevProjection[16]{};
    float _prevViewRotation[16]{};
    int32_t _prevCameraBlock[3]{};
    float _prevCameraFraction[3]{};

    LuisaComputeProgram<shaders::TitanClusterCullP1Signature> _cullP1Program;
    LuisaComputeProgram<shaders::TitanClusterCullP2Signature> _cullP2Program;
    LuisaComputeProgram<shaders::TitanCullScanBlocksSignature> _cullScanBlocksProgram;
    LuisaComputeProgram<shaders::TitanCullScanAddSignature> _cullScanAddProgram;
    LuisaComputeProgram<shaders::TitanClusterCullScatterSignature> _cullScatterProgram;
    LuisaComputeProgram<shaders::TitanHiZMip0Signature> _hiZMip0Program;
    LuisaComputeProgram<shaders::TitanHiZMipSignature> _hiZMipProgram;
    LuisaComputeProgram<shaders::TitanVisBufferMergeP2Signature> _visMergeP2Program;
};

}  // namespace luciora
