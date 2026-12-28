#pragma once

#include "compiler/luisa_compiler.h"

#include <cstdint>

namespace luciora::shaders {

struct alignas(16) TitanHistogramParams {
    uint32_t Width;
    uint32_t Height;
    float MinLogLum;
    float InvLogLumRange;
};
static_assert(sizeof(TitanHistogramParams) == 16);

struct alignas(16) TitanAdaptExposureParams {
    uint32_t PixelCount;
    float MinLogLum;
    float LogLumRange;
    float DeltaTimeSec;
    float SpeedUp;
    float SpeedDown;
    float ManualExposureEv;
    uint32_t Flags;  // bit 0: autoExposure, bit 1: resetHistory
    float MinEv;
    float MaxEv;
    float Pad[2];
};
static_assert(sizeof(TitanAdaptExposureParams) == 48);

struct alignas(16) TitanBloomParams {
    uint32_t DstWidth;
    uint32_t DstHeight;
    uint32_t UseKarisAverage;
    float RadiusScale;
};
static_assert(sizeof(TitanBloomParams) == 16);

inline constexpr uint32_t kTitanDisplayFlagHasDirectShadow = 1u << 0u;
inline constexpr uint32_t kTitanDisplayFlagHasVsm = 1u << 1u;
inline constexpr uint32_t kTitanDisplayFlagHasHeightmap = 1u << 2u;
inline constexpr uint32_t kTitanDisplayFlagHasCortao = 1u << 3u;

struct alignas(16) TitanDisplayResolveParams {
    uint32_t ViewTransform;  // 0=agx, 1=agx_punchy, 2=tony_mc_mapface, 3=pbr_neutral, 4=aces, 5=clamp
    uint32_t DebugView;      // 0..17
    float ManualExposureScale;
    float BloomStrength;
    uint32_t UseAutoExposure;
    float MinEv;
    float MaxEv;
    uint32_t DebugFlags;  // kTitanDisplayFlagHas*
    float InvProj[16];
    float InvViewRot[16];
    float VsmLightRight[3];
    float VsmZHalfExtent;
    float VsmLightUp[3];
    uint32_t VsmCascadeCount;
    float VsmLightForward[3];
    uint32_t Pad0;
    float VsmCameraRel[4];             // xyz: camera_block - vsm_anchor_block + camera_fraction
    int32_t VsmCascadeOriginSnap[16];  // 4 ints per cascade: pageOriginX, pageOriginY, zSnapStep, 0
    float VsmCascadeBounds[16];        // 4 floats per cascade: pageSize, invPageSize, radius, zOrigin
    int32_t HmapOriginCell[4];         // L0_X, L0_Z, L1_X, L1_Z
    int32_t HmapAnchorBlock[4];        // AnchorX (even), AnchorY, AnchorZ (even), 0
    float HmapCameraRel[4];            // xyz: camera_block - hmap_anchor_block + camera_fraction
};
static_assert(sizeof(TitanDisplayResolveParams) == 400);

using TitanHistogramSignature = compiler::LuisaComputeSignature<
    TitanHistogramParams,
    compiler::LuisaImage2DTag<float>,
    compiler::LuisaRWBufferTag<uint32_t>>;

using TitanAdaptExposureSignature = compiler::LuisaComputeSignature<
    TitanAdaptExposureParams,
    compiler::LuisaBufferTag<uint32_t>,
    compiler::LuisaRWBufferTag<float>>;

using TitanBloomSignature = compiler::LuisaComputeSignature<
    TitanBloomParams,
    compiler::LuisaImage2DTag<float>,
    compiler::LuisaRWImage2DTag<float>>;

using TitanBloomUpsampleSignature = compiler::LuisaComputeSignature<
    TitanBloomParams,
    compiler::LuisaImage2DTag<float>,
    compiler::LuisaImage2DTag<float>,
    compiler::LuisaRWImage2DTag<float>>;

using TitanDisplayResolveSignature = compiler::LuisaRasterSignature<
    TitanDisplayResolveParams,
    compiler::LuisaImage2DTag<float>,     // HdrColor
    compiler::LuisaImage2DTag<float>,     // Bloom
    compiler::LuisaImage2DTag<uint32_t>,  // VisBuffer
    compiler::LuisaImage2DTag<uint32_t>,  // TileMask
    compiler::LuisaImage2DTag<float>,     // GBufferA
    compiler::LuisaImage2DTag<uint32_t>,  // GBufferB
    compiler::LuisaImage2DTag<uint32_t>,  // GBufferC
    compiler::LuisaImage2DTag<float>,     // Velocity
    compiler::LuisaImage2DTag<float>,     // SkyViewLut
    compiler::LuisaImage2DTag<float>,     // TransmittanceLut
    compiler::LuisaVolume3DTag<float>,    // AerialPerspective3D
    compiler::LuisaImage2DTag<float>,     // MainDepth (depth aspect SRV)
    compiler::LuisaImage2DTag<float>,     // DirectShadowMask (RG8_UNORM or 1x1 fallback)
    compiler::LuisaImage2DTag<float>,     // HeightClipmap (1024x512 RG16_FLOAT or 1x1 fallback)
    compiler::LuisaImage2DTag<float>,     // Cortao (RGBA8_UNORM or 1x1 fallback)
    compiler::LuisaBufferTag<float>,      // ExposureState (4 floats: scale, targetEv, avgLogLum, adaptedEv)
    compiler::LuisaBufferTag<uint32_t>,   // HistogramCopy (256 bins)
    compiler::LuisaBufferTag<uint32_t>,   // VsmPageTable (1024 uints or 16B dummy)
    compiler::LuisaBufferTag<uint32_t>>;  // VsmDirtyPageBitset (32 uints or 16B dummy)

[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanHistogramSignature> TitanLuminanceHistogramShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanAdaptExposureSignature> TitanAdaptExposureShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanBloomSignature> TitanBloomDownsampleShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanBloomUpsampleSignature> TitanBloomUpsampleShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TitanDisplayResolveSignature> TitanDisplayResolveShaderDesc() noexcept;

}  // namespace luciora::shaders
