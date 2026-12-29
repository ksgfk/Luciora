#pragma once

#include "program/luisa_program.h"
#include "shader/titan_post_shaders.h"
#include "world/world_pipeline.h"

#include <chrono>
#include <cstdint>

#include <radray/runtime/gpu_resource.h>

namespace luciora {

struct TitanPostSettings {
    uint32_t ViewTransform{0u};  // 0=agx, 1=agx_punchy, 2=tony_mc_mapface, 3=pbr_neutral, 4=aces, 5=clamp
    uint32_t DebugView{0u};      // 0..17
    bool AutoExposure{true};
    float ExposureEv{0.0f};
    float MinEv{-4.0f};
    float MaxEv{8.0f};
    float BloomStrength{0.04f};
};

struct TitanPostInputs {
    radray::RDGTextureHandle HdrColor{};
    radray::RDGTextureHandle Mirror{};
    radray::RDGTextureHandle VisBuffer{};
    radray::RDGTextureHandle TileMask{};
    radray::RDGTextureHandle GBufferA{};
    radray::RDGTextureHandle GBufferB{};
    radray::RDGTextureHandle GBufferC{};
    radray::RDGTextureHandle Velocity{};
    radray::RDGTextureHandle SkyViewLut{};
    radray::RDGTextureHandle TransmittanceLut{};
    radray::RDGTextureHandle AerialPerspective3D{};
    radray::RDGTextureHandle MainDepth{};
    radray::RDGTextureHandle DirectShadowMask{};
    radray::RDGTextureHandle HeightClipmap{};
    radray::RDGTextureHandle Cortao{};
    radray::RDGBufferHandle VsmPageTable{};
    radray::RDGBufferHandle VsmDirtyPageBitset{};
    radray::RDGTextureHandle FallbackWhite{};
    radray::RDGTextureHandle FallbackBlack{};
    uint32_t Width{0u};
    uint32_t Height{0u};
    bool ResetHistory{false};
    bool MainDepthIsColor{false};
    bool HasDirectShadow{false};
    bool HasVsm{false};
    bool HasHeightmap{false};
    bool HasCortao{false};
    float InvProj[16]{};
    float InvViewRot[16]{};
    float VsmLightRight[3]{};
    float VsmLightUp[3]{};
    float VsmLightForward[3]{};
    float VsmCameraRel[3]{};
    uint32_t VsmCascadeCount{0u};
    float VsmZHalfExtent{0.0f};
    int32_t VsmCascadeOriginSnap[16]{};
    float VsmCascadeBounds[16]{};
    int32_t HmapOriginCell[4]{};
    int32_t HmapAnchorBlock[4]{};
    float HmapCameraRel[4]{};
};

class TitanPostProcess final {
public:
    void Reset() noexcept;
    void InvalidateHistory() noexcept;
    [[nodiscard]] bool Build(
        WorldGraph& graph,
        const TitanPostSettings& settings,
        const TitanPostInputs& inputs);
    void CommitState() noexcept;
    void RollbackState() noexcept;
    [[nodiscard]] bool HasHistory() const noexcept;

private:
    struct PendingState {
        bool Valid{false};
        std::chrono::steady_clock::time_point FrameTime{};
    };

    bool EnsurePrograms(LuisaShaderRuntime& luisa);
    bool EnsureExposureBuffer(radray::gpu::Device& device);

    radray::IntrusivePtr<radray::GpuBuffer> _exposureState;
    bool _hasHistory{};
    std::chrono::steady_clock::time_point _lastFrameTime{};
    PendingState _pending{};

    LuisaComputeProgram<shaders::TitanHistogramSignature> _histogramProgram;
    LuisaComputeProgram<shaders::TitanAdaptExposureSignature> _adaptProgram;
    LuisaComputeProgram<shaders::TitanBloomSignature> _bloomDownProgram;
    LuisaComputeProgram<shaders::TitanBloomUpsampleSignature> _bloomUpProgram;
    LuisaRasterProgram<shaders::TitanDisplayResolveSignature> _displayResolveProgram;
};

}  // namespace luciora
