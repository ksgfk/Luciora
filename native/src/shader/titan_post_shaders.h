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

using TitanHistogramSignature = compiler::LuisaComputeSignature<
    TitanHistogramParams,
    compiler::LuisaImage2DTag<float>,
    compiler::LuisaRWBufferTag<uint32_t>>;

using TitanAdaptExposureSignature = compiler::LuisaComputeSignature<
    TitanAdaptExposureParams,
    compiler::LuisaRWBufferTag<uint32_t>,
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
    compiler::LuisaBufferTag<float>,      // ExposureState (4 floats: scale, targetEv, avgLogLum, adaptedEv)
    compiler::LuisaBufferTag<uint32_t>>;  // HistogramCopy (256 bins)

[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanHistogramSignature> TitanLuminanceHistogramShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanAdaptExposureSignature> TitanAdaptExposureShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanBloomSignature> TitanBloomDownsampleShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanBloomUpsampleSignature> TitanBloomUpsampleShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TitanDisplayResolveSignature> TitanDisplayResolveShaderDesc() noexcept;

}  // namespace luciora::shaders
