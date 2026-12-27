#pragma once

#include "shader/luisa_compiler.h"

#include <cstdint>

namespace luciora::compiler {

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

struct alignas(16) TitanDisplayResolveParams {
    uint32_t ViewTransform;  // 0=agx, 1=agx_punchy, 2=tony_mc_mapface, 3=pbr_neutral, 4=aces, 5=clamp
    uint32_t DebugView;      // 0..12
    float ManualExposureScale;
    float BloomStrength;
    uint32_t UseAutoExposure;
    float MinEv;
    float MaxEv;
    float Pad;
};
static_assert(sizeof(TitanDisplayResolveParams) == 32);

using TitanHistogramSignature = LuisaComputeSignature<
    TitanHistogramParams,
    LuisaImage2DTag<float>,
    LuisaRWBufferTag<uint32_t>>;

using TitanAdaptExposureSignature = LuisaComputeSignature<
    TitanAdaptExposureParams,
    LuisaRWBufferTag<uint32_t>,
    LuisaRWBufferTag<float>>;

using TitanBloomSignature = LuisaComputeSignature<
    TitanBloomParams,
    LuisaImage2DTag<float>,
    LuisaRWImage2DTag<float>>;

using TitanBloomUpsampleSignature = LuisaComputeSignature<
    TitanBloomParams,
    LuisaImage2DTag<float>,
    LuisaImage2DTag<float>,
    LuisaRWImage2DTag<float>>;

using TitanDisplayResolveSignature = LuisaRasterSignature<
    TitanDisplayResolveParams,
    LuisaImage2DTag<float>,     // HdrColor
    LuisaImage2DTag<float>,     // Bloom
    LuisaImage2DTag<uint32_t>,  // VisBuffer
    LuisaImage2DTag<uint32_t>,  // TileMask
    LuisaImage2DTag<float>,     // GBufferA
    LuisaImage2DTag<uint32_t>,  // GBufferB
    LuisaImage2DTag<uint32_t>,  // GBufferC
    LuisaImage2DTag<float>,     // Velocity
    LuisaImage2DTag<float>,     // SkyViewLut
    LuisaImage2DTag<float>,     // TransmittanceLut
    LuisaVolume3DTag<float>,    // AerialPerspective3D
    LuisaBufferTag<float>,      // ExposureState (4 floats: scale, targetEv, avgLogLum, adaptedEv)
    LuisaBufferTag<uint32_t>>;  // HistogramCopy (256 bins)

[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaComputeShaderDesc<TitanHistogramSignature> TitanLuminanceHistogramShaderDesc() noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaComputeShaderDesc<TitanAdaptExposureSignature> TitanAdaptExposureShaderDesc() noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaComputeShaderDesc<TitanBloomSignature> TitanBloomDownsampleShaderDesc() noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaComputeShaderDesc<TitanBloomUpsampleSignature> TitanBloomUpsampleShaderDesc() noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TitanDisplayResolveSignature> TitanDisplayResolveShaderDesc() noexcept;

}  // namespace luciora::compiler
