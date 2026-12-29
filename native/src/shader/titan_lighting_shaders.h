#pragma once

#include "compiler/luisa_compiler.h"

#include <cstdint>

namespace luciora::shaders {

inline constexpr uint32_t kTitanLightingFlagHasCortao = 1u << 4u;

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
    float VsmLightRight[4];  // xyz: light Right axis, w: outerCenterLightX - camLightX
    float VsmLightUp[4];     // xyz: light Up axis, w: outerCenterLightY - camLightY
    float VsmOuterRadius;
    uint32_t VsmFlags;       // bit 0: HasStatic360, bit 1: TrackingSun, bit 2: TrackingMoon, bit 3: Active
    float VsmCamRelZOrigin;  // outer zOrigin - dot(CameraRel, LightForward)
    float VsmZHalfExtent;
};
static_assert(sizeof(TitanLightingParams) == 272);

using TitanDeferredLightingSignature = compiler::LuisaComputeSignature<
    TitanLightingParams,
    compiler::LuisaImage2DTag<float>,     // GBufferA
    compiler::LuisaImage2DTag<uint32_t>,  // GBufferB
    compiler::LuisaImage2DTag<uint32_t>,  // GBufferC
    compiler::LuisaImage2DTag<float>,     // MainDepth
    compiler::LuisaImage2DTag<uint32_t>,  // TileMaterialMask
    compiler::LuisaImage2DTag<float>,     // PreHdr0A
    compiler::LuisaImage2DTag<float>,     // TransmittanceLut
    compiler::LuisaImage2DTag<float>,     // SkyViewLut
    compiler::LuisaImage2DTag<float>,     // TurquinLut
    compiler::LuisaVolume3DTag<float>,    // AerialPerspective3D
    compiler::LuisaImage2DTag<float>,     // DirectShadowMask (RG8_UNORM or 1x1 white)
    compiler::LuisaImage2DTag<float>,     // CortaoTex (RGBA16_FLOAT: RG=oct bentWorld, B=AO, A=conf)
    compiler::LuisaRWImage2DTag<float>>;  // HdrOut

[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanDeferredLightingSignature> TitanDeferredLightingShaderDesc() noexcept;

}  // namespace luciora::shaders
