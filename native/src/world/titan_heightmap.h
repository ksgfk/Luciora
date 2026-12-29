#pragma once

#include "abi/device_info.h"
#include "core/visible_scene.h"
#include "program/luisa_program.h"
#include "shader/titan_shadow_shaders.h"
#include "world/world_pipeline.h"

#include <radray/runtime/gpu_resource.h>

#include <cstdint>

namespace luciora {

struct TitanHeightmapSettings {
    bool AllowReadback{false};
    uint32_t MaxClustersPerSplatBatch{0u};
};

struct TitanHeightmapClusterInput {
    radray::RDGBufferHandle Buffer{};
    uint32_t SolidCount{0u};
    uint32_t CutoutCount{0u};
};

struct TitanHeightmapOutputs {
    radray::RDGTextureHandle Clipmap{};
    int32_t OriginCell[4]{};                      // L0_X, L0_Z, L1_X, L1_Z
    int32_t AnchorBlock[4]{};                     // AnchorX (even), AnchorY, AnchorZ (even), 0
    float CameraRel[4]{0.0f, 0.0f, 0.0f, -2.0f};  // xyz: camera_block - anchor_block + camera_fraction; w: raw lightDir.y (-2 if none)
    bool Active{false};
};

// Persistent dual-cascade toroidal 2D terrain height clipmap (1 m near + 2 m far)
// backing distant mountain horizon shadows and reusable 2.5D terrain height queries.
class TitanHeightmap final {
public:
    void Reset() noexcept;
    void Invalidate() noexcept;

    [[nodiscard]] bool Build(
        WorldGraph& graph,
        const CompiledWorldFrame& frame,
        const TitanHeightmapSettings& settings,
        TitanHeightmapOutputs& out,
        const TitanHeightmapClusterInput* prepackedClusters = nullptr);

    void CommitState() noexcept;
    void RollbackState() noexcept;

    [[nodiscard]] static uint32_t MaxClustersPerSplatDispatch(const DeviceCaps& caps) noexcept;

    [[nodiscard]] bool HasCommittedState() const noexcept;
    [[nodiscard]] uint32_t LastUpdatedCells() const noexcept;
    [[nodiscard]] bool WasUpdatedThisFrame() const noexcept;
    [[nodiscard]] bool WasFullRebuildThisFrame() const noexcept;
    [[nodiscard]] uint32_t LastReplayedDirtyBoxCount() const noexcept;
    [[nodiscard]] DirtyJournalCursor LastCommittedCursor() const noexcept;
    [[nodiscard]] uint64_t SplatClusterCapacity() const noexcept;

private:
    struct PendingState {
        bool Valid{false};
        bool InvalidateOnCommit{false};
        bool Updated{false};
        bool FullRebuild{false};
        DirtyJournalCursor Cursor{};
        uint32_t DimensionFlags{0u};
        int32_t AnchorBlock[3]{};
        int32_t OriginCell[4]{};
        uint32_t UpdatedCells{0u};
        uint32_t ReplayedDirtyBoxCount{0u};
    };

    bool EnsurePrograms(LuisaShaderRuntime& luisa);
    bool EnsurePersistentResources(radray::gpu::Device& device, bool allowReadback);

    radray::IntrusivePtr<radray::GpuBuffer> _accumBuffer;
    radray::IntrusivePtr<radray::GpuTexture> _clipmapTexture;
    radray::IntrusivePtr<radray::GpuBuffer> _splatClusterBuffer;
    uint64_t _splatClusterCapacity{0u};
    bool _allowReadback{false};

    bool _hasState{false};
    DirtyJournalCursor _cachedDirtyCursor{};
    uint32_t _cachedDimensionFlags{0u};
    int32_t _anchorBlock[3]{};
    int32_t _originCell[4]{};
    uint32_t _lastUpdatedCells{0u};
    bool _updatedThisFrame{false};
    bool _wasFullRebuildThisFrame{false};
    uint32_t _lastReplayedDirtyBoxCount{0u};
    PendingState _pending{};

    LuisaComputeProgram<shaders::TitanHmapClearSignature> _clearProgram;
    LuisaComputeProgram<shaders::TitanHmapSplatSignature> _splatProgram;
    LuisaComputeProgram<shaders::TitanHmapResolveSignature> _resolveProgram;
};

}  // namespace luciora
