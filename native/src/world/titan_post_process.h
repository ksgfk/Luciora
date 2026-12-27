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
    uint32_t DebugView{0u};      // 0..12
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
    radray::RDGTextureHandle FallbackBlack{};
    uint32_t Width{0u};
    uint32_t Height{0u};
    bool ResetHistory{false};
};

class TitanPostProcess final {
public:
    void Reset() noexcept;
    [[nodiscard]] bool Build(
        WorldGraph& graph,
        const TitanPostSettings& settings,
        const TitanPostInputs& inputs);

private:
    bool EnsurePrograms(LuisaShaderRuntime& luisa);
    bool EnsureExposureBuffer(radray::gpu::Device& device);

    radray::IntrusivePtr<radray::GpuBuffer> _exposureState;
    bool _hasHistory{};
    std::chrono::steady_clock::time_point _lastFrameTime{};

    LuisaComputeProgram<compiler::TitanHistogramSignature> _histogramProgram;
    LuisaComputeProgram<compiler::TitanAdaptExposureSignature> _adaptProgram;
    LuisaComputeProgram<compiler::TitanBloomSignature> _bloomDownProgram;
    LuisaComputeProgram<compiler::TitanBloomUpsampleSignature> _bloomUpProgram;
    LuisaRasterProgram<compiler::TitanDisplayResolveSignature> _displayResolveProgram;
};

}  // namespace luciora
