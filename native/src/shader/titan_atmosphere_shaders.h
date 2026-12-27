#pragma once

#include "compiler/luisa_compiler.h"

#include <cstdint>

namespace luciora::shaders {

struct alignas(16) TitanAtmosphereParams {
    float SunDir[3];
    float SunIntensity;
    float MoonDir[3];
    float MoonIntensity;
    float PlanetRadiusKm;
    float AtmosphereRadiusKm;
    float CameraAltitudeKm;
    float Turbidity;
    float RainLevel;
    float ThunderLevel;
    uint32_t DimensionFlags;
    uint32_t CameraMedium;
};
static_assert(sizeof(TitanAtmosphereParams) == 64);

struct alignas(16) TitanAerialParams {
    float InvProj[16];
    float InvViewRot[16];
    TitanAtmosphereParams Atmo;
    float MaxDistKm;
    uint32_t VolumeSize;
    uint32_t Pad[2];
};
static_assert(sizeof(TitanAerialParams) == 208);

using TurquinLutSignature = compiler::LuisaComputeSignature<compiler::LuisaRWImage2DTag<float>>;
using AtmosphereTransmittanceSignature = compiler::LuisaComputeSignature<
    TitanAtmosphereParams,
    compiler::LuisaRWImage2DTag<float>>;
using AtmosphereMultiScatterSignature = compiler::LuisaComputeSignature<
    TitanAtmosphereParams,
    compiler::LuisaImage2DTag<float>,
    compiler::LuisaRWImage2DTag<float>>;
using AtmosphereSkyViewSignature = compiler::LuisaComputeSignature<
    TitanAtmosphereParams,
    compiler::LuisaImage2DTag<float>,
    compiler::LuisaImage2DTag<float>,
    compiler::LuisaRWImage2DTag<float>>;
using AtmosphereAerialSignature = compiler::LuisaComputeSignature<
    TitanAerialParams,
    compiler::LuisaImage2DTag<float>,
    compiler::LuisaImage2DTag<float>,
    compiler::LuisaRWVolume3DTag<float>>;

[[nodiscard]] compiler::LuisaComputeShaderDesc<TurquinLutSignature> TurquinMultiScatterLutShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<AtmosphereTransmittanceSignature> AtmosphereTransmittanceShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<AtmosphereMultiScatterSignature> AtmosphereMultiScatterShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<AtmosphereSkyViewSignature> AtmosphereSkyViewShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<AtmosphereAerialSignature> AtmosphereAerialPerspectiveShaderDesc() noexcept;

}  // namespace luciora::shaders
