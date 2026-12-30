#pragma once

#include "core/visible_scene.h"
#include "program/luisa_program.h"
#include "shader/titan_lighting_shaders.h"
#include "shader/titan_pipeline_shaders.h"
#include "world/titan_ao.h"
#include "world/titan_atmosphere.h"
#include "world/titan_cull.h"
#include "world/titan_heightmap.h"
#include "world/titan_post_process.h"
#include "world/titan_vsm.h"
#include "world/world_pipeline.h"

#include <radray/runtime/gpu_resource.h>

#include <cstdint>
#include <vector>

namespace luciora {

class TitanWorldPipeline final : public WorldPipeline {
public:
    enum class ViewTransform : uint32_t {
        Agx = 0,
        AgxPunchy = 1,
        TonyMcMapface = 2,
        PbrNeutral = 3,
        Aces = 4,
        Clamp = 5
    };

    enum class DebugView : uint32_t {
        None = 0,
        VisClusters = 1,
        TileClassification = 2,
        Albedo = 3,
        WorldNormal = 4,
        GeometricNormal = 5,
        RoughnessMetallic = 6,
        Ao = 7,
        MaterialId = 8,
        EmissiveLightmap = 9,
        MotionVectors = 10,
        SkyAerialLut = 11,
        ExposureHistogram = 12,
        DirectShadow = 13,
        VsmPages = 14,
        HeightClipmap = 15,
        Cortao = 16,
        BentNormal = 17
    };

    enum class AoMode : uint32_t {
        Cortao = 0,
        Off = 1
    };

    enum class AoQuality : uint32_t {
        Low = 0,
        Medium = 1,
        High = 2
    };

    bool Configure(std::string_view json) override;
    void OnDeactivate() noexcept override;
    TranslucencyRequirements Translucency() const noexcept override;
    CanvasMode Mode() const noexcept override;
    bool SetupGraph(WorldGraph& graph, const CompiledWorldFrame& frame) override;
    void CommitFrameState() noexcept override;
    void RollbackFrameState() noexcept override;

    [[nodiscard]] const TitanCull& Cull() const noexcept;
    [[nodiscard]] const TitanVsm& Vsm() const noexcept;
    [[nodiscard]] const TitanHeightmap& Heightmap() const noexcept;
    [[nodiscard]] const TitanPostProcess& PostProcess() const noexcept;
    [[nodiscard]] bool HasCachedVisibleClusters() const noexcept;
    [[nodiscard]] bool HasPendingFrameState() const noexcept;
    [[nodiscard]] uint64_t VisibleClusterCapacity() const noexcept;
    [[nodiscard]] uint64_t VisibleClusterUploadCount() const noexcept;
    [[nodiscard]] bool LastFrameRanOrderedForward() const noexcept;
    [[nodiscard]] uint32_t LastFrameCrumblingOverlayDraws() const noexcept;

private:
    enum class HistoryAction : uint8_t {
        KeepFrozen = 0,
        Commit = 1,
        Invalidate = 2
    };

    struct VisiblePageKey {
        const radray::GpuBuffer* Buffer{};
        uint64_t Size{};
        uint64_t Capacity{};

        friend bool operator==(const VisiblePageKey&, const VisiblePageKey&) = default;
    };
    struct VisibleLayerKey {
        uint32_t SectionId{};
        uint32_t LayerAndMask{};

        friend bool operator==(const VisibleLayerKey&, const VisibleLayerKey&) = default;
    };

    struct PendingFrameState {
        bool Active{false};
        HistoryAction CullAction{HistoryAction::Invalidate};
        const WorldRenderer* CullScene{};
        uint32_t CullWidth{0u};
        uint32_t CullHeight{0u};
        HistoryAction AoAction{HistoryAction::Invalidate};
        HistoryAction PostAction{HistoryAction::Invalidate};
        HistoryAction AtmosphereAction{HistoryAction::KeepFrozen};
        HistoryAction HeightmapAction{HistoryAction::KeepFrozen};
        HistoryAction VsmAction{HistoryAction::KeepFrozen};
        bool VisibleTouched{false};
        bool VisibleUploaded{false};
        bool VisibleBufferReallocated{false};
        bool VisibleCacheValid{false};
        bool VisibleSolidExtended{false};
        bool VisibleCutoutExtended{false};
        DirtyJournalCursor VisibleCursor{};
        const radray::GpuBuffer* VisibleBufferPtr{};
        uint32_t VisibleSolidCount{0u};
        uint32_t VisibleCutoutCount{0u};
        std::vector<VisiblePageKey> VisiblePages;
        std::vector<VisibleLayerKey> VisibleLayers;
        bool RanOrderedForward{false};
        uint32_t CrumblingOverlayDraws{0u};
    };

    bool EnsurePrograms(LuisaShaderRuntime& luisa);
    void InvalidateVisibleClusterCache() noexcept;
    void ClearPendingFrameState() noexcept;

    ViewTransform _viewTransform{ViewTransform::Agx};
    DebugView _debugView{DebugView::None};
    bool _autoExposure{true};
    float _exposureEv{0.0f};
    float _minEv{-4.0f};
    float _maxEv{8.0f};
    float _bloomStrength{0.04f};
    float _atmosphereTurbidity{1.0f};
    AoMode _aoMode{AoMode::Cortao};
    AoQuality _aoQuality{AoQuality::Medium};
    float _aoRadius{2.5f};
    bool _shadows{true};
    uint32_t _vsmCascades{shaders::kTitanVsmMaxCascades};
    bool _pcss{true};
    bool _contactShadows{true};
    bool _horizonShadows{true};

    TitanAo _ao;
    TitanAtmosphere _atmosphere;
    TitanCull _cull;
    TitanHeightmap _heightmap;
    TitanVsm _vsm;
    TitanPostProcess _postProcess;

    radray::IntrusivePtr<radray::GpuBuffer> _visibleClusterBuffer;
    uint64_t _visibleClusterCapacity{0u};
    bool _hasCachedVisibleClusters{false};
    bool _cachedVisibleSolidExtended{false};
    bool _cachedVisibleCutoutExtended{false};
    DirtyJournalCursor _cachedVisibleCursor{};
    const radray::GpuBuffer* _cachedVisibleBufferPtr{};
    uint32_t _cachedVisibleSolidCount{0u};
    uint32_t _cachedVisibleCutoutCount{0u};
    std::vector<VisiblePageKey> _cachedVisiblePages;
    std::vector<VisibleLayerKey> _cachedVisibleLayers;
    uint64_t _visibleClusterUploadCount{0u};
    bool _lastFrameRanOrderedForward{false};
    uint32_t _lastFrameCrumblingOverlayDraws{0u};
    PendingFrameState _pendingFrame{};

    LuisaRasterProgram<shaders::WorldCanvasSignature> _canvasProgram;
    LuisaRasterProgram<shaders::TitanVisBufferSolidSignature> _visSolidProgram;
    LuisaComputeProgram<shaders::TitanResolve0ASignature> _resolve0AProgram;
    LuisaComputeProgram<shaders::TitanTileClassifySignature> _tileClassifyProgram;
    LuisaComputeProgram<shaders::TitanDeferredLightingSignature> _deferredLightingProgram;
};

}  // namespace luciora
