#pragma once

#include "shader/luisa_compiler.h"

#include <cstdint>

namespace luciora::compiler {

struct alignas(16) TitanLightingParams {
    float InvProj[16];
    float InvViewRot[16];
    float SunDir[3];
    float SunIntensity;
    float MoonDir[3];
    float MoonIntensity;
    float SkyBaseColor[3];
    float RainLevel;
    float ThunderLevel;
    float Turbidity;
    float AerialMaxDistM;
    float TimeSeconds;
    uint32_t ScreenWidth;
    uint32_t ScreenHeight;
    uint32_t DimensionFlags;
    uint32_t CameraMedium;
    float PlanetRadiusKm;
    float AtmosphereRadiusKm;
    float CameraAltitudeKm;
    uint32_t HasEnv;
};
static_assert(sizeof(TitanLightingParams) == 224);

using TitanDeferredLightingSignature = LuisaComputeSignature<
    TitanLightingParams,
    LuisaImage2DTag<float>,     // GBufferA
    LuisaImage2DTag<uint32_t>,  // GBufferB
    LuisaImage2DTag<uint32_t>,  // GBufferC
    LuisaImage2DTag<float>,     // MainDepth
    LuisaImage2DTag<uint32_t>,  // TileMaterialMask
    LuisaImage2DTag<float>,     // PreHdr0A
    LuisaImage2DTag<float>,     // TransmittanceLut
    LuisaImage2DTag<float>,     // SkyViewLut
    LuisaImage2DTag<float>,     // TurquinLut
    LuisaVolume3DTag<float>,    // AerialPerspective3D
    LuisaRWImage2DTag<float>>;  // HdrOut

[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaComputeShaderDesc<TitanDeferredLightingSignature> TitanDeferredLightingShaderDesc() noexcept;

}  // namespace luciora::compiler
