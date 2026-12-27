#pragma once

#include "program/luisa_program.h"
#include "shader/titan_atmosphere_shaders.h"
#include "world/world_pipeline.h"

#include <radray/runtime/gpu_resource.h>

namespace luciora {

struct TitanAtmosphereOutputs {
    radray::RDGTextureHandle TurquinLut{};
    radray::RDGTextureHandle TransmittanceLut{};
    radray::RDGTextureHandle MultiScatterLut{};
    radray::RDGTextureHandle SkyViewLut{};
    radray::RDGTextureHandle AerialPerspective3D{};
    shaders::TitanAtmosphereParams Params{};
    float AerialMaxDistM{512.0f};
};

[[nodiscard]] bool InvertMatrix4x4(const float (&in)[16], float (&out)[16]) noexcept;

class TitanAtmosphere final {
public:
    void Reset() noexcept;
    [[nodiscard]] bool Build(
        WorldGraph& graph,
        const CompiledWorldFrame& frame,
        float turbidity,
        TitanAtmosphereOutputs& out);

private:
    bool EnsurePrograms(LuisaShaderRuntime& luisa);
    bool EnsurePersistentTextures(radray::gpu::Device& device);

    radray::IntrusivePtr<radray::GpuTexture> _turquinLut;
    radray::IntrusivePtr<radray::GpuTexture> _transmittanceLut;
    radray::IntrusivePtr<radray::GpuTexture> _multiScatterLut;
    bool _turquinReady{};
    bool _staticLutsReady{};
    float _cachedTurbidity{-1.0f};
    float _cachedRain{-1.0f};
    float _cachedThunder{-1.0f};
    uint32_t _cachedDimensionFlags{UINT32_MAX};

    LuisaComputeProgram<shaders::TurquinLutSignature> _turquinProgram;
    LuisaComputeProgram<shaders::AtmosphereTransmittanceSignature> _transmittanceProgram;
    LuisaComputeProgram<shaders::AtmosphereMultiScatterSignature> _multiScatterProgram;
    LuisaComputeProgram<shaders::AtmosphereSkyViewSignature> _skyViewProgram;
    LuisaComputeProgram<shaders::AtmosphereAerialSignature> _aerialProgram;
};

}  // namespace luciora
