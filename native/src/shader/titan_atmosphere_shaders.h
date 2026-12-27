#pragma once

#include "shader/luisa_compiler.h"

#include <cstdint>

namespace luciora::compiler {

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

using TurquinLutSignature = LuisaComputeSignature<LuisaRWImage2DTag<float>>;
using AtmosphereTransmittanceSignature = LuisaComputeSignature<
    TitanAtmosphereParams,
    LuisaRWImage2DTag<float>>;
using AtmosphereMultiScatterSignature = LuisaComputeSignature<
    TitanAtmosphereParams,
    LuisaImage2DTag<float>,
    LuisaRWImage2DTag<float>>;
using AtmosphereSkyViewSignature = LuisaComputeSignature<
    TitanAtmosphereParams,
    LuisaImage2DTag<float>,
    LuisaImage2DTag<float>,
    LuisaRWImage2DTag<float>>;
using AtmosphereAerialSignature = LuisaComputeSignature<
    TitanAerialParams,
    LuisaImage2DTag<float>,
    LuisaImage2DTag<float>,
    LuisaRWVolume3DTag<float>>;

[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaComputeShaderDesc<TurquinLutSignature> TurquinMultiScatterLutShaderDesc() noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaComputeShaderDesc<AtmosphereTransmittanceSignature> AtmosphereTransmittanceShaderDesc() noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaComputeShaderDesc<AtmosphereMultiScatterSignature> AtmosphereMultiScatterShaderDesc() noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaComputeShaderDesc<AtmosphereSkyViewSignature> AtmosphereSkyViewShaderDesc() noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaComputeShaderDesc<AtmosphereAerialSignature> AtmosphereAerialPerspectiveShaderDesc() noexcept;

}  // namespace luciora::compiler
