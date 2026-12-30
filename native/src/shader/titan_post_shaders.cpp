#include "shader/titan_post_shaders.h"

#include "builtin_shader_common.h"
#include "compiler/luisa_dsl_compile.h"
#include "shader/titan_shadow_shaders.h"

LUISA_STRUCT(luciora::shaders::TitanHistogramParams, Width, Height, MinLogLum, InvLogLumRange){};
LUISA_STRUCT(luciora::shaders::TitanAdaptExposureParams,
             PixelCount, MinLogLum, LogLumRange, DeltaTimeSec,
             SpeedUp, SpeedDown, ManualExposureEv, Flags, MinEv, MaxEv, Pad){};
LUISA_STRUCT(luciora::shaders::TitanBloomParams, DstWidth, DstHeight, UseKarisAverage, RadiusScale){};
LUISA_STRUCT(luciora::shaders::TitanDisplayResolveParams,
             ViewTransform, DebugView, ManualExposureScale, BloomStrength,
             UseAutoExposure, MinEv, MaxEv, DebugFlags,
             InvProj, InvViewRot,
             VsmLightRight, VsmZHalfExtent, VsmLightUp, VsmCascadeCount,
             VsmLightForward, Pad0, VsmCameraRel,
             VsmCascadeOriginSnap, VsmCascadeBounds,
             HmapOriginCell, HmapAnchorBlock, HmapCameraRel){};

namespace luciora::shaders {
namespace {

using namespace luisa::compute;  // NOLINT(google-build-using-namespace)

Float Luma709(const Float3& c) {
    return dot(c, make_float3(0.2126f, 0.7152f, 0.0722f));
}

Float2 DecodeOct16(const UInt& x, const UInt& y) {
    $float ox = (cast<float>(x) / 65535.f) * 2.f - 1.f;
    $float oy = (cast<float>(y) / 65535.f) * 2.f - 1.f;
    return make_float2(ox, oy);
}

Float3 UnpackOctNormal(const Float2& e) {
    $float3 v = make_float3(e.x, e.y, 1.f - abs(e.x) - abs(e.y));
    $float t = luisa::compute::max(-v.z, 0.f);
    $float sx = select(t, -t, v.x >= 0.f);
    $float sy = select(t, -t, v.y >= 0.f);
    return normalize(make_float3(v.x + sx, v.y + sy, v.z));
}

Float3 DecodeOct8Packed(const UInt& packed) {
    $float ox = (cast<float>(packed & 255u) / 255.f) * 2.f - 1.f;
    $float oy = (cast<float>((packed >> 8u) & 255u) / 255.f) * 2.f - 1.f;
    return UnpackOctNormal(make_float2(ox, oy));
}

Float HalfBitsToFloat(const UInt& h) {
    $uint sign = (h & 0x8000u) << 16u;
    $uint expBits = (h >> 10u) & 0x1Fu;
    $uint mant = h & 0x03FFu;
    $uint normalBits = sign | ((expBits + 112u) << 23u) | (mant << 13u);
    $uint infBits = sign | 0x7F800000u | (mant << 13u);
    $float normalVal = as<float>(select(normalBits, infBits, expBits == 31u));
    $float subVal = cast<float>(mant) * (1.f / 16777216.f);
    $float signedSub = select(subVal, -subVal, (h & 0x8000u) != 0u);
    return select(normalVal, signedSub, expBits == 0u);
}

// Troy Sobotka's AgX default contrast polynomial (6th order fit).
Float3 AgxDefaultContrastApprox(const Float3& x) {
    $float3 x2 = x * x;
    $float3 x4 = x2 * x2;
    return 15.5f * x4 * x2 - 40.14f * x4 * x + 31.96f * x4 - 6.868f * x2 * x + 0.4298f * x2 + 0.1191f * x - 0.00232f;
}

Float3 ApplyAgx(const Float3& colorLinear, bool punchy) {
    // Rec.709 / sRGB -> AgX inset matrix (column-major).
    const luisa::float3x3 kInset = luisa::make_float3x3(
        luisa::make_float3(0.842479062253094f, 0.0423282422610123f, 0.0423756549057051f),
        luisa::make_float3(0.0784335999999992f, 0.878468636469772f, 0.0784336f),
        luisa::make_float3(0.0792237451477643f, 0.0791661274605434f, 0.879142973793104f));
    const luisa::float3x3 kOutset = luisa::make_float3x3(
        luisa::make_float3(1.19687900512017f, -0.0528968517574562f, -0.0529716355144438f),
        luisa::make_float3(-0.0980208811401368f, 1.15190312990417f, -0.0980434501171241f),
        luisa::make_float3(-0.0990297440797205f, -0.0989611768448433f, 1.15107367264116f));
    constexpr float kMinEv = -12.47393f;
    constexpr float kMaxEv = 4.026069f;

    $float3 c = luisa::compute::max(colorLinear, make_float3(0.f));
    c = kInset * c;
    c = luisa::compute::max(c, make_float3(1e-10f));
    c = (log2(c) - kMinEv) / (kMaxEv - kMinEv);
    c = saturate(c);
    c = saturate(AgxDefaultContrastApprox(c));
    if (punchy) {
        c = pow(c, make_float3(1.35f));
        $float lum = Luma709(c);
        c = make_float3(lum) + 1.2f * (c - make_float3(lum));
    }
    c = kOutset * c;
    // AgX polynomial outputs ~2.2-encoded display values; convert back to linear before sRGB encode.
    return saturate(pow(luisa::compute::max(c, make_float3(0.f)), make_float3(2.2f)));
}

// Analytical approximation inspired by TonyMcMapface stimulus compression (hue-preserving highlight rolloff).
Float3 ApplyTonyApprox(const Float3& colorLinear) {
    $float3 c = luisa::compute::max(colorLinear, make_float3(0.f));
    $float3 stimulus = c / (c + make_float3(1.f));
    $float peak = luisa::compute::max(c.x, luisa::compute::max(c.y, c.z));
    $float mappedPeak = peak / (peak + 1.f);
    $float3 huePreserved = c * (mappedPeak / luisa::compute::max(peak, 1e-5f));
    $float desat = saturate((peak - 0.75f) / (peak + 3.0f));
    return saturate(lerp(huePreserved, stimulus, desat * 0.65f));
}

// Khronos PBR Neutral 2024 exact reference view transform.
Float3 ApplyPbrNeutral(const Float3& colorLinear) {
    constexpr float kStartCompression = 0.8f - 0.04f;
    constexpr float kDesaturation = 0.15f;
    $float3 c = luisa::compute::max(colorLinear, make_float3(0.f));
    $float x = luisa::compute::min(c.x, luisa::compute::min(c.y, c.z));
    $float offset = select(0.04f, x - 6.25f * x * x, x < 0.08f);
    c -= offset;
    $float peak = luisa::compute::max(c.x, luisa::compute::max(c.y, c.z));
    $float3 out = c;
    $if(peak >= kStartCompression) {
        $float d = 1.f - kStartCompression;
        $float newPeak = 1.f - (d * d) / (peak + d - kStartCompression);
        out *= newPeak / luisa::compute::max(peak, 1e-6f);
        $float g = 1.f - 1.f / (kDesaturation * (peak - newPeak) + 1.f);
        out = lerp(out, make_float3(newPeak), g);
    };
    return saturate(out);
}

Float3 ApplyAces(const Float3& colorLinear) {
    $float3 x = luisa::compute::max(colorLinear, make_float3(0.f));
    $float3 a = x * (2.51f * x + 0.03f);
    $float3 b = x * (2.43f * x + 0.59f) + 0.14f;
    return saturate(a / luisa::compute::max(b, make_float3(1e-4f)));
}

Float3 HashColor(const UInt& id) {
    $uint h = id * 747796405u + 2891336453u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    h = (h >> 22u) ^ h;
    return make_float3(
        cast<float>(h & 255u) / 255.f,
        cast<float>((h >> 8u) & 255u) / 255.f,
        cast<float>((h >> 16u) & 255u) / 255.f);
}

// Clamp in float domain before flooring to int32_t so extreme world coords or NaN cannot trigger UB.
Int SafePageFloor(const Float& scaledCoord, const Int& origin) {
    $float lo = cast<float>(origin) - 2.f;
    $float hi = cast<float>(origin + 16) + 2.f;
    $float safe = select(lo, luisa::compute::min(scaledCoord, hi), scaledCoord >= lo);
    return cast<int32_t>(floor(safe));
}

Int SafeHmapCellFloor(const Float& coord, const Int& relOrig) {
    $float lo = cast<float>(relOrig) - 4.f;
    $float hi = cast<float>(relOrig + static_cast<int32_t>(kTitanHmapGridDim)) + 4.f;
    $float safe = select(lo, luisa::compute::min(coord, hi), coord >= lo);
    return cast<int32_t>(floor(safe));
}

Float3 ElevationColorRamp(const Float& heightRelToCam) {
    $float t = saturate((heightRelToCam + 32.f) * (1.f / 128.f));
    $float3 c0 = make_float3(0.12f, 0.28f, 0.68f);
    $float3 c1 = make_float3(0.16f, 0.65f, 0.62f);
    $float3 c2 = make_float3(0.88f, 0.72f, 0.22f);
    $float3 c3 = make_float3(0.96f, 0.94f, 0.90f);
    $float3 col = c0;
    $if(t < (1.f / 3.f)) {
        col = lerp(c0, c1, t * 3.f);
    }
    $elif(t < (2.f / 3.f)) {
        col = lerp(c1, c2, (t - (1.f / 3.f)) * 3.f);
    }
    $else {
        col = lerp(c2, c3, (t - (2.f / 3.f)) * 3.f);
    };
    return col;
}

Float3 ShadeHeightClipmapSample(const Float& solidY, const Float& canopyY, const Float& refY) {
    $float3 emptyCol = make_float3(0.05f, 0.05f, 0.09f);
    $bool hasSolid = solidY > -16000.f;
    $bool hasCanopy = canopyY > -16000.f;
    $float3 outCol = emptyCol;
    $if(hasSolid) {
        $float3 elevCol = ElevationColorRamp(solidY - refY);
        $bool canopyAbove = hasCanopy & (canopyY > solidY + 0.1f);
        outCol = select(elevCol, lerp(elevCol, make_float3(0.20f, 0.92f, 0.32f), 0.55f), canopyAbove);
    }
    $elif(hasCanopy) {
        $float t = saturate((canopyY - refY + 32.f) * (1.f / 128.f));
        outCol = make_float3(0.10f + 0.15f * t, 0.58f + 0.34f * t, 0.22f + 0.12f * t);
    };
    return outCol;
}

bool CompileLuminanceHistogram(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel2D kernel = [](const Var<TitanHistogramParams>& params,
                         ImageVar<float> hdrColor,
                         BufferVar<uint32_t> histogram) {
        // Requires AddLuisaComputePassFullWorkgroups so all 256 lanes in edge workgroups
        // run localBins zero-init, sync_block(), and global flush while only in-bounds pixels read hdrColor.
        set_block_size(16u, 16u, 1u);
        Shared<uint32_t> localBins{256u};
        $uint localIdx = thread_id().y * 16u + thread_id().x;
        localBins[localIdx] = 0u;
        sync_block();

        $uint2 px = dispatch_id().xy();
        $if((px.x < params.Width) & (px.y < params.Height)) {
            $float3 c = hdrColor.read(px).xyz();
            $float lum = Luma709(luisa::compute::max(c, make_float3(0.f)));
            $uint bin = 0u;
            $if(lum > 1e-5f) {
                $float t = saturate((log2(lum) - params.MinLogLum) * params.InvLogLumRange);
                bin = luisa::compute::min(cast<uint32_t>(t * 254.f + 1.f), 255u);
            };
            // Subtle center-weighted metering (1x border, 2x center).
            $float2 uv = (make_float2(px) + 0.5f) / make_float2(cast<float>(luisa::compute::max(params.Width, 1u)),
                                                                cast<float>(luisa::compute::max(params.Height, 1u)));
            $float2 centered = uv - 0.5f;
            $uint weight = select(1u, 2u, dot(centered, centered) < 0.09f);
            localBins.atomic(bin).fetch_add(weight);
        };
        sync_block();
        $uint binVal = localBins[localIdx];
        $if(binVal != 0u) {
            histogram.atomic(localIdx).fetch_add(binVal);
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanHistogramSignature>(target, kernel, out, error);
}

bool CompileAdaptExposure(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel1D kernel = [](const Var<TitanAdaptExposureParams>& params,
                         BufferVar<uint32_t> histogram,
                         BufferVar<float> state) {
        set_block_size(256u, 1u, 1u);
        Shared<uint32_t> counts{256u};
        Shared<uint32_t> totals{256u};
        Shared<float> weightedSums{256u};
        Shared<uint32_t> validWeights{256u};

        $uint bin = thread_id().x;
        $uint c = histogram.read(bin);
        counts[bin] = c;
        totals[bin] = c;
        sync_block();

        // Parallel prefix sum across 256 bins to trim dark 10% and bright 2%.
        for (uint32_t stride = 1u; stride < 256u; stride <<= 1u) {
            $uint addVal = 0u;
            $if(bin >= stride) {
                addVal = totals[bin - stride];
            };
            sync_block();
            totals[bin] = totals[bin] + addVal;
            sync_block();
        }
        $uint totalWeight = totals[255u];
        $uint loCut = cast<uint32_t>(cast<float>(totalWeight) * 0.10f);
        $uint hiCut = cast<uint32_t>(cast<float>(totalWeight) * 0.98f);
        $uint prev = 0u;
        $if(bin > 0u) {
            prev = totals[bin - 1u];
        };
        $uint curr = totals[bin];
        $uint clampedLo = luisa::compute::max(prev, loCut);
        $uint clampedHi = luisa::compute::min(curr, hiCut);
        $uint kept = select(0u, clampedHi - clampedLo, clampedHi > clampedLo);

        $float binLog = params.MinLogLum + (cast<float>(bin) - 0.5f) / 254.f * params.LogLumRange;
        weightedSums[bin] = select(0.f, cast<float>(kept) * binLog, bin > 0u);
        validWeights[bin] = select(0u, kept, bin > 0u);
        sync_block();

        // Tree reduction for trimmed weighted log luminance.
        for (uint32_t s = 128u; s > 0u; s >>= 1u) {
            $if(bin < s) {
                weightedSums[bin] = weightedSums[bin] + weightedSums[bin + s];
                validWeights[bin] = validWeights[bin] + validWeights[bin + s];
            };
            sync_block();
        }

        $if(bin == 0u) {
            $float avgLog = select(params.MinLogLum, weightedSums[0u] / cast<float>(validWeights[0u]), validWeights[0u] > 0u);
            $float targetEv = clamp(-avgLog + log2(0.18f) + params.ManualExposureEv, params.MinEv, params.MaxEv);
            $bool autoMode = (params.Flags & 1u) != 0u;
            $bool resetHist = (params.Flags & 2u) != 0u;
            $float prevEv = state.read(3u);
            $float adaptedEv = params.ManualExposureEv;
            $if(autoMode) {
                $if(resetHist) {
                    adaptedEv = targetEv;
                }
                $else {
                    $float speed = select(params.SpeedDown, params.SpeedUp, targetEv < prevEv);
                    $float alpha = 1.f - exp(-luisa::compute::max(params.DeltaTimeSec, 0.f) * speed);
                    adaptedEv = lerp(prevEv, targetEv, saturate(alpha));
                };
            };
            state.write(0u, exp2(adaptedEv));
            state.write(1u, targetEv);
            state.write(2u, avgLog);
            state.write(3u, adaptedEv);
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanAdaptExposureSignature>(target, kernel, out, error);
}

bool CompileBloomDownsample(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel2D kernel = [](const Var<TitanBloomParams>& params,
                         ImageVar<float> src,
                         ImageVar<float> dst) {
        set_block_size(8u, 8u, 1u);
        $uint2 tid = dispatch_id().xy();
        $if((tid.x < params.DstWidth) & (tid.y < params.DstHeight)) {
            $float2 uv = (make_float2(tid) + 0.5f) / make_float2(cast<float>(params.DstWidth), cast<float>(params.DstHeight));
            $uint2 srcSz = src.size();
            $float2 texel = make_float2(1.f) / make_float2(luisa::compute::max(srcSz, make_uint2(1u)));
            auto tap = [&](float ox, float oy) {
                return luisa::compute::max(
                    src.sample(uv + make_float2(ox, oy) * texel, SamplerFilter::LINEAR_POINT, SamplerAddress::EDGE).xyz(),
                    make_float3(0.f));
            };
            // CoD:AW 13-tap energy-conserving downsample filter.
            $float3 a = tap(-2.f, 2.f);
            $float3 b = tap(0.f, 2.f);
            $float3 c = tap(2.f, 2.f);
            $float3 d = tap(-2.f, 0.f);
            $float3 e = tap(0.f, 0.f);
            $float3 f = tap(2.f, 0.f);
            $float3 g = tap(-2.f, -2.f);
            $float3 h = tap(0.f, -2.f);
            $float3 i = tap(2.f, -2.f);
            $float3 j = tap(-1.f, 1.f);
            $float3 k = tap(1.f, 1.f);
            $float3 l = tap(-1.f, -1.f);
            $float3 m = tap(1.f, -1.f);

            $float3 res = make_float3(0.f);
            $if(params.UseKarisAverage != 0u) {
                // Normalized partial Karis average (Jimenez SIGGRAPH 2014): suppresses single-pixel fireflies
                // while preserving true HDR energy instead of clamping highlights below 1.0.
                $float3 g0 = (j + k + l + m) * 0.25f;
                $float3 g1 = (a + b + d + e) * 0.25f;
                $float3 g2 = (b + c + e + f) * 0.25f;
                $float3 g3 = (d + e + g + h) * 0.25f;
                $float3 g4 = (e + f + h + i) * 0.25f;
                $float w0 = 0.5f / (1.f + Luma709(g0));
                $float w1 = 0.125f / (1.f + Luma709(g1));
                $float w2 = 0.125f / (1.f + Luma709(g2));
                $float w3 = 0.125f / (1.f + Luma709(g3));
                $float w4 = 0.125f / (1.f + Luma709(g4));
                $float invWeight = 1.f / luisa::compute::max(w0 + w1 + w2 + w3 + w4, 1e-5f);
                res = (g0 * w0 + g1 * w1 + g2 * w2 + g3 * w3 + g4 * w4) * invWeight;
            }
            $else {
                res = e * 0.125f +
                      (a + c + g + i) * 0.03125f +
                      (b + d + f + h) * 0.0625f +
                      (j + k + l + m) * 0.125f;
            };
            dst.write(tid, make_float4(res.x, res.y, res.z, 1.f));
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanBloomSignature>(target, kernel, out, error);
}

bool CompileBloomUpsample(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel2D kernel = [](const Var<TitanBloomParams>& params,
                         ImageVar<float> lowSrc,
                         ImageVar<float> highSrc,
                         ImageVar<float> dst) {
        set_block_size(8u, 8u, 1u);
        $uint2 tid = dispatch_id().xy();
        $if((tid.x < params.DstWidth) & (tid.y < params.DstHeight)) {
            $float2 uv = (make_float2(tid) + 0.5f) / make_float2(cast<float>(params.DstWidth), cast<float>(params.DstHeight));
            $uint2 lowSz = lowSrc.size();
            $float2 texel = (make_float2(params.RadiusScale) / make_float2(luisa::compute::max(lowSz, make_uint2(1u))));
            auto tap = [&](float ox, float oy) {
                return lowSrc.sample(uv + make_float2(ox, oy) * texel, SamplerFilter::LINEAR_POINT, SamplerAddress::EDGE).xyz();
            };
            // 3x3 tent filter upsample.
            $float3 tent = (tap(-1.f, -1.f) + tap(1.f, -1.f) + tap(-1.f, 1.f) + tap(1.f, 1.f)) * (1.f / 16.f) +
                           (tap(0.f, -1.f) + tap(-1.f, 0.f) + tap(1.f, 0.f) + tap(0.f, 1.f)) * (2.f / 16.f) +
                           tap(0.f, 0.f) * (4.f / 16.f);
            $float3 hi = highSrc.read(tid).xyz();
            // Energy-conserving blend keeps flat regions at unit gain across all mip levels.
            $float3 sum = lerp(hi, tent, 0.5f);
            dst.write(tid, make_float4(sum.x, sum.y, sum.z, 1.f));
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanBloomUpsampleSignature>(target, kernel, out, error);
}

bool CompileDisplayResolve(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    auto vs = MakeScreenVertexKernel();
    RasterStageKernel<float4(float4,
                             TitanDisplayResolveParams,
                             Image<float>, Image<float>,
                             Image<uint32_t>, Image<uint32_t>,
                             Image<float>, Image<uint32_t>, Image<uint32_t>,
                             Image<float>,
                             Image<float>, Image<float>, Volume<float>,
                             Image<float>, Image<float>, Image<float>, Image<float>,
                             Buffer<float>, Buffer<uint32_t>, Buffer<uint32_t>, Buffer<uint32_t>)>
        ps = [](const Var<float4>& pos,
                const Var<TitanDisplayResolveParams>& params,
                ImageVar<float> hdrColor,
                ImageVar<float> bloom,
                ImageVar<uint32_t> visBuffer,
                ImageVar<uint32_t> tileMask,
                ImageVar<float> gbufferA,
                ImageVar<uint32_t> gbufferB,
                ImageVar<uint32_t> gbufferC,
                ImageVar<float> velocity,
                ImageVar<float> skyViewLut,
                ImageVar<float> transLut,
                VolumeVar<float> aerialVol,
                ImageVar<float> mainDepth,
                ImageVar<float> directShadowMask,
                ImageVar<float> heightClipmap,
                ImageVar<float> cortaoTex,
                BufferVar<float> exposureState,
                BufferVar<uint32_t> histogram,
                BufferVar<uint32_t> vsmPageTable,
                BufferVar<uint32_t> vsmDirtyPageBitset) {
            auto encodeSrgb = MakeEncodeSrgbCallable();
            auto loadMat4 = MakeLoadMat4Callable();
            auto clampedRead = [](const ImageVar<float>& img, const UInt2& coord) {
                $uint2 sz = img.size();
                return img.read(make_uint2(
                    luisa::compute::min(coord.x, luisa::compute::max(sz.x, 1u) - 1u),
                    luisa::compute::min(coord.y, luisa::compute::max(sz.y, 1u) - 1u)));
            };
            $uint2 p = make_uint2(cast<uint32_t>(pos.x), cast<uint32_t>(pos.y));
            $uint2 screenSz = hdrColor.size();
            $float2 uv = (make_float2(p) + 0.5f) / make_float2(luisa::compute::max(screenSz, make_uint2(1u)));
            $float depth = clampedRead(mainDepth, p).x;
            $bool hasDirectShadow = (params.DebugFlags & kTitanDisplayFlagHasDirectShadow) != 0u;
            $bool hasVsm = (params.DebugFlags & kTitanDisplayFlagHasVsm) != 0u;
            $bool hasHeightmap = (params.DebugFlags & kTitanDisplayFlagHasHeightmap) != 0u;
            $bool hasCortao = (params.DebugFlags & kTitanDisplayFlagHasCortao) != 0u;
            $float3 skyBg = make_float3(0.06f, 0.08f, 0.11f);

            $float autoScale = exposureState.read(0u);
            $float exposureScale = select(params.ManualExposureScale, autoScale, params.UseAutoExposure != 0u);
            $float3 hdr = luisa::compute::max(hdrColor.read(p).xyz(), make_float3(0.f));
            $if(params.BloomStrength > 0.f) {
                $float3 bl = bloom.sample(uv, SamplerFilter::LINEAR_POINT, SamplerAddress::EDGE).xyz();
                hdr = lerp(hdr, bl, params.BloomStrength);
            };
            $float3 exposed = hdr * exposureScale;
            $float3 mapped = saturate(exposed);
            $switch(params.ViewTransform) {
                $case(0u) { mapped = ApplyAgx(exposed, false); };
                $case(1u) { mapped = ApplyAgx(exposed, true); };
                $case(2u) { mapped = ApplyTonyApprox(exposed); };
                $case(3u) { mapped = ApplyPbrNeutral(exposed); };
                $case(4u) { mapped = ApplyAces(exposed); };
                $default { mapped = saturate(exposed); };
            };
            $float3 srgbMain = make_float3(encodeSrgb(mapped.x), encodeSrgb(mapped.y), encodeSrgb(mapped.z));
            $float3 outRgb = srgbMain;

            $switch(params.DebugView) {
                $case(0u) {
                    outRgb = srgbMain;
                };
                $case(1u) {
                    // vis_clusters: 64-quad cluster pseudocolor heatmap from VisBuffer.
                    $uint vis = visBuffer.read(p).x;
                    $uint clusterId = vis >> 6u;
                    outRgb = select(HashColor(clusterId), srgbMain * 0.25f, vis == 0u);
                };
                $case(2u) {
                    // tile_classification: 8x8 tile material bitmask overlay.
                    $uint2 tileCoord = p >> 3u;
                    $uint2 tileSz = tileMask.size();
                    $uint mask = tileMask.read(make_uint2(luisa::compute::min(tileCoord.x, luisa::compute::max(tileSz.x, 1u) - 1u),
                                                          luisa::compute::min(tileCoord.y, luisa::compute::max(tileSz.y, 1u) - 1u)))
                                     .x;
                    $float3 tint = make_float3(0.f);
                    $if((mask & 1u) != 0u) { tint += make_float3(0.05f, 0.15f, 0.35f); };   // SKY
                    $if((mask & 2u) != 0u) { tint += make_float3(0.50f, 0.45f, 0.05f); };   // PRELIT_0A
                    $if((mask & 4u) != 0u) { tint += make_float3(0.08f, 0.40f, 0.12f); };   // STANDARD_PBR
                    $if((mask & 8u) != 0u) { tint += make_float3(0.05f, 0.45f, 0.55f); };   // METALLIC
                    $if((mask & 16u) != 0u) { tint += make_float3(0.35f, 0.55f, 0.05f); };  // FOLIAGE_SSS
                    $if((mask & 32u) != 0u) { tint += make_float3(0.60f, 0.10f, 0.20f); };  // EMISSIVE
                    $bool onBorder = ((p.x & 7u) == 0u) | ((p.y & 7u) == 0u);
                    outRgb = select(lerp(srgbMain, saturate(tint), 0.55f), make_float3(0.95f), onBorder);
                };
                $case(3u) {
                    // albedo (GBufferA.rgb)
                    $float3 alb = gbufferA.read(p).xyz();
                    outRgb = make_float3(encodeSrgb(alb.x), encodeSrgb(alb.y), encodeSrgb(alb.z));
                };
                $case(4u) {
                    // world_normal (GBufferB.xy)
                    $uint4 gb = gbufferB.read(p);
                    $uint4 gc = gbufferC.read(p);
                    $float3 n = UnpackOctNormal(DecodeOct16(gb.x, gb.y));
                    outRgb = select(n * 0.5f + 0.5f, make_float3(0.04f, 0.04f, 0.06f), ((gc.y >> 4u) & 1u) == 0u);
                };
                $case(5u) {
                    // geometric_normal (GBufferB.z)
                    $uint4 gb = gbufferB.read(p);
                    $uint4 gc = gbufferC.read(p);
                    $float3 gn = DecodeOct8Packed(gb.z);
                    outRgb = select(gn * 0.5f + 0.5f, make_float3(0.04f, 0.04f, 0.06f), ((gc.y >> 4u) & 1u) == 0u);
                };
                $case(6u) {
                    // roughness_metallic (R=roughness, G=metallic or dielectric F0*4, B=isMetallic)
                    $uint4 gb = gbufferB.read(p);
                    $uint4 gc = gbufferC.read(p);
                    $float rough = cast<float>(gb.w & 255u) / 255.f;
                    $float rm = cast<float>((gb.w >> 8u) & 255u) / 255.f;
                    $bool isMetal = ((gc.y >> 4u) & 2u) != 0u;
                    $float specVis = select(rm * 0.25f * 4.f, rm, isMetal);
                    outRgb = select(make_float3(rough, specVis, select(0.f, 1.f, isMetal)),
                                    make_float3(0.03f), ((gc.y >> 4u) & 1u) == 0u);
                };
                $case(7u) {
                    // ao (GBufferA.a)
                    $float ao = gbufferA.read(p).w;
                    outRgb = make_float3(ao);
                };
                $case(8u) {
                    // material_id (GBufferC.x)
                    $uint4 gc = gbufferC.read(p);
                    outRgb = select(HashColor(gc.x), make_float3(0.04f, 0.04f, 0.06f), ((gc.y >> 4u) & 1u) == 0u);
                };
                $case(9u) {
                    // emissive_lightmap (R=blockLight, G=skyLight, B=emissive)
                    $uint4 gc = gbufferC.read(p);
                    $float bl = cast<float>(gc.z & 255u) / 255.f;
                    $float sl = cast<float>((gc.z >> 8u) & 255u) / 255.f;
                    $float em = saturate(HalfBitsToFloat(gc.w));
                    outRgb = make_float3(bl, sl, em);
                };
                $case(10u) {
                    // motion_vectors (amplified velocity around 0.5 grey)
                    $float2 v = velocity.read(p).xy();
                    outRgb = saturate(make_float3(v.x * 16.f + 0.5f, v.y * 16.f + 0.5f, 0.5f));
                };
                $case(11u) {
                    // sky_aerial_lut composite view
                    $if(uv.x < 0.5f) {
                        $if(uv.y < 0.5f) {
                            $float2 luv = uv * 2.f;
                            $float3 sky = skyViewLut.sample(luv, SamplerFilter::LINEAR_POINT, SamplerAddress::EDGE).xyz() * exposureScale;
                            $float3 tm = ApplyAgx(sky, false);
                            outRgb = make_float3(encodeSrgb(tm.x), encodeSrgb(tm.y), encodeSrgb(tm.z));
                        }
                        $else {
                            $float2 luv = make_float2(uv.x * 2.f, (uv.y - 0.5f) * 2.f);
                            outRgb = transLut.sample(luv, SamplerFilter::LINEAR_POINT, SamplerAddress::EDGE).xyz();
                        };
                    }
                    $else {
                        $float2 luv = make_float2((uv.x - 0.5f) * 2.f, uv.y);
                        $float zSlice = 0.95f;
                        $float4 ap = aerialVol.sample(make_float3(luv.x, luv.y, zSlice), SamplerFilter::LINEAR_POINT, SamplerAddress::EDGE);
                        $float3 sc = ApplyAgx(ap.xyz() * (exposureScale * 32.f), false);
                        $float extVis = saturate((1.f - ap.w) * 24.f);
                        outRgb = saturate(make_float3(encodeSrgb(sc.x), encodeSrgb(sc.y), encodeSrgb(sc.z)) + make_float3(0.f, 0.f, extVis * 0.25f));
                    };
                };
                $case(12u) {
                    // exposure_histogram overlaid on bottom-left quarter (Minecraft mainRenderTarget is Y-up: uv.y = 0 is bottom).
                    outRgb = srgbMain;
                    $if((uv.x > 0.04f) & (uv.x < 0.54f) & (uv.y > 0.04f) & (uv.y < 0.32f)) {
                        $float hx = (uv.x - 0.04f) / 0.50f;
                        $float hy = (uv.y - 0.04f) / 0.28f;
                        $uint bin = luisa::compute::min(cast<uint32_t>(hx * 256.f), 255u);
                        $uint binVal = histogram.read(bin);
                        $float totalPixels = cast<float>(luisa::compute::max(screenSz.x * screenSz.y, 1u));
                        $float bar = saturate(cast<float>(binVal) / luisa::compute::max(totalPixels * 0.04f, 1.f));
                        // Map adapted exposure's mid-grey log2 luminance onto the same [-8, +12] histogram axis.
                        $float adaptedLogLum = -exposureState.read(3u) + log2(0.18f);
                        $float evNorm = saturate((adaptedLogLum - (-8.f)) * (1.f / 20.f));
                        $bool isEvLine = abs(hx - evNorm) < 0.006f;
                        $float3 bg = srgbMain * 0.2f + make_float3(0.03f, 0.04f, 0.05f);
                        $float3 fg = select(make_float3(0.25f, 0.78f, 0.45f), make_float3(0.95f, 0.85f, 0.2f), isEvLine);
                        outRgb = select(bg, fg, (hy <= bar) | isEvLine);
                    };
                };
                $case(13u) {
                    // direct_shadow: RG8_UNORM DirectShadowMask.x on valid geometry, distinct dark background on sky.
                    $if(depth > 0.f) {
                        $float vis = 1.f;
                        $if(hasDirectShadow) {
                            vis = clampedRead(directShadowMask, p).x;
                        };
                        outRgb = make_float3(vis);
                    }
                    $else {
                        outRgb = skyBg;
                    };
                };
                $case(14u) {
                    // vsm_pages: finest VSM cascade residency / dirty redraw / dynamic rigid overlay + cascade grid.
                    $if(depth > 0.f) {
                        $float3 unallocCol = make_float3(0.28f, 0.12f, 0.28f);
                        outRgb = unallocCol;
                        $if(hasVsm & (params.VsmCascadeCount > 0u)) {
                            $float2 ndc = uv * 2.f - 1.f;
                            $float4 viewH = loadMat4(params.InvProj) * make_float4(ndc.x, ndc.y, depth, 1.f);
                            $if(abs(viewH.w) > 1e-6f) {
                                $float3 viewPos = viewH.xyz() / viewH.w;
                                $float3 camRelPos = (loadMat4(params.InvViewRot) * make_float4(viewPos, 0.f)).xyz();
                                $float3 anchorRelPos = camRelPos + make_float3(params.VsmCameraRel[0],
                                                                               params.VsmCameraRel[1],
                                                                               params.VsmCameraRel[2]);
                                $float3 right = make_float3(params.VsmLightRight[0], params.VsmLightRight[1], params.VsmLightRight[2]);
                                $float3 up = make_float3(params.VsmLightUp[0], params.VsmLightUp[1], params.VsmLightUp[2]);
                                $float3 fwd = make_float3(params.VsmLightForward[0], params.VsmLightForward[1], params.VsmLightForward[2]);
                                $float lx = dot(anchorRelPos, right);
                                $float ly = dot(anchorRelPos, up);
                                $float lz = dot(anchorRelPos, fwd);

                                $bool found = false;
                                $uint chosenC = 0u;
                                $uint chosenVPage = 0u;
                                $float chosenTileU = 0.5f;
                                $float chosenTileV = 0.5f;
                                for (uint32_t c = 0u; c < kTitanVsmMaxCascades; ++c) {
                                    $if((!found) & (c < params.VsmCascadeCount)) {
                                        $int originX = params.VsmCascadeOriginSnap[c * 4u + 0u];
                                        $int originY = params.VsmCascadeOriginSnap[c * 4u + 1u];
                                        $float pageSize = params.VsmCascadeBounds[c * 4u + 0u];
                                        $float invPageSize = params.VsmCascadeBounds[c * 4u + 1u];
                                        $float zOrigin = params.VsmCascadeBounds[c * 4u + 3u];
                                        $float fx = lx * invPageSize;
                                        $float fy = ly * invPageSize;
                                        $int wx = SafePageFloor(fx, originX);
                                        $int wy = SafePageFloor(fy, originY);
                                        $bool inside = (wx >= originX) & (wx < originX + 16) &
                                                       (wy >= originY) & (wy < originY + 16) &
                                                       (abs(lz - zOrigin) <= params.VsmZHalfExtent);
                                        $if(inside) {
                                            $uint tx = as<uint32_t>(wx) & 15u;
                                            $uint ty = as<uint32_t>(wy) & 15u;
                                            chosenC = c;
                                            chosenVPage = c * kTitanVsmPagesPerCascade + ty * kTitanVsmGridDim + tx;
                                            chosenTileU = (lx - cast<float>(wx) * pageSize) * invPageSize;
                                            chosenTileV = (ly - cast<float>(wy) * pageSize) * invPageSize;
                                            found = true;
                                        };
                                    };
                                }

                                $if(found) {
                                    $uint entry = vsmPageTable.read(chosenVPage);
                                    $uint dirty = (vsmDirtyPageBitset.read(chosenVPage >> 5u) >> (chosenVPage & 31u)) & 1u;
                                    $uint dynPlusOne = (entry >> kTitanVsmPageDynamicShift) & kTitanVsmPageDynamicMask;
                                    $bool resident = (entry & kTitanVsmPageResidentClean) != 0u;

                                    $float3 statusCol = unallocCol;
                                    $if(dynPlusOne != 0u) {
                                        statusCol = make_float3(0.12f, 0.32f, 0.96f);  // Blue: dynamic rigid overlay
                                    }
                                    $elif(dirty != 0u) {
                                        statusCol = make_float3(0.95f, 0.16f, 0.14f);  // Red: statically redrawn
                                    }
                                    $elif(resident) {
                                        statusCol = make_float3(0.14f, 0.88f, 0.24f);  // Green: static cache hit
                                    };

                                    $float3 cascadeCol = make_float3(0.20f, 0.92f, 0.95f);
                                    $switch(chosenC) {
                                        $case(0u) { cascadeCol = make_float3(0.20f, 0.92f, 0.95f); };
                                        $case(1u) { cascadeCol = make_float3(0.96f, 0.88f, 0.18f); };
                                        $case(2u) { cascadeCol = make_float3(0.96f, 0.50f, 0.15f); };
                                        $default { cascadeCol = make_float3(0.88f, 0.25f, 0.92f); };
                                    };
                                    $float edgeDist = luisa::compute::min(
                                        luisa::compute::min(chosenTileU, 1.f - chosenTileU),
                                        luisa::compute::min(chosenTileV, 1.f - chosenTileV));
                                    outRgb = select(statusCol, lerp(statusCol, cascadeCol, 0.85f), edgeDist < 0.035f);
                                };
                            };
                        };
                    }
                    $else {
                        outRgb = skyBg;
                    };
                };
                $case(15u) {
                    // height_clipmap: world elevation/canopy shading + bottom-left dual-level unwrapped minimap.
                    outRgb = skyBg;
                    $uint2 hmapSize = heightClipmap.size();
                    $bool hmapValid = hasHeightmap &
                                      (hmapSize.x >= kTitanHmapAtlasWidth) &
                                      (hmapSize.y >= kTitanHmapAtlasHeight);
                    $float refY = params.HmapCameraRel[1];
                    $if((depth > 0.f) & hmapValid) {
                        $float2 ndc = uv * 2.f - 1.f;
                        $float4 viewH = loadMat4(params.InvProj) * make_float4(ndc.x, ndc.y, depth, 1.f);
                        $if(abs(viewH.w) > 1e-6f) {
                            $float3 viewPos = viewH.xyz() / viewH.w;
                            $float3 camRelPos = (loadMat4(params.InvViewRot) * make_float4(viewPos, 0.f)).xyz();
                            $float3 relPos = camRelPos + make_float3(params.HmapCameraRel[0],
                                                                     params.HmapCameraRel[1],
                                                                     params.HmapCameraRel[2]);
                            $int relOrig0X = params.HmapOriginCell[0] - params.HmapAnchorBlock[0];
                            $int relOrig0Z = params.HmapOriginCell[1] - params.HmapAnchorBlock[2];
                            $int c0X = SafeHmapCellFloor(relPos.x, relOrig0X);
                            $int c0Z = SafeHmapCellFloor(relPos.z, relOrig0Z);
                            $bool inL0 = (c0X >= relOrig0X) & (c0X < relOrig0X + static_cast<int32_t>(kTitanHmapGridDim)) &
                                         (c0Z >= relOrig0Z) & (c0Z < relOrig0Z + static_cast<int32_t>(kTitanHmapGridDim));
                            $float2 hSample = make_float2(kTitanHmapEmptyHeight, kTitanHmapEmptyHeight);
                            $if(inL0) {
                                $uint tx = (as<uint32_t>(params.HmapAnchorBlock[0]) + as<uint32_t>(c0X)) & (kTitanHmapGridDim - 1u);
                                $uint ty = (as<uint32_t>(params.HmapAnchorBlock[2]) + as<uint32_t>(c0Z)) & (kTitanHmapGridDim - 1u);
                                hSample = heightClipmap.read(make_uint2(tx, ty)).xy();
                            }
                            $else {
                                $int anchorCell1X = params.HmapAnchorBlock[0] / 2;
                                $int anchorCell1Z = params.HmapAnchorBlock[2] / 2;
                                $int relOrig1X = params.HmapOriginCell[2] - anchorCell1X;
                                $int relOrig1Z = params.HmapOriginCell[3] - anchorCell1Z;
                                $int c1X = SafeHmapCellFloor(relPos.x * 0.5f, relOrig1X);
                                $int c1Z = SafeHmapCellFloor(relPos.z * 0.5f, relOrig1Z);
                                $bool inL1 = (c1X >= relOrig1X) & (c1X < relOrig1X + static_cast<int32_t>(kTitanHmapGridDim)) &
                                             (c1Z >= relOrig1Z) & (c1Z < relOrig1Z + static_cast<int32_t>(kTitanHmapGridDim));
                                $if(inL1) {
                                    $uint tx = kTitanHmapGridDim +
                                               ((as<uint32_t>(anchorCell1X) + as<uint32_t>(c1X)) & (kTitanHmapGridDim - 1u));
                                    $uint ty = (as<uint32_t>(anchorCell1Z) + as<uint32_t>(c1Z)) & (kTitanHmapGridDim - 1u);
                                    hSample = heightClipmap.read(make_uint2(tx, ty)).xy();
                                };
                            };
                            outRgb = ShadeHeightClipmapSample(hSample.x, hSample.y, refY);
                        };
                    }
                    $elif(depth > 0.f) {
                        outRgb = make_float3(0.10f, 0.10f, 0.14f);
                    };

                    // Bottom-left unwrapped dual-level minimap (Mirror is Y-up: uv.y = 0 is visual bottom).
                    // Left half: Level 0 (512x512 m); Right half: Level 1 (1024x1024 m).
                    $if((uv.x >= 0.02f) & (uv.x <= 0.54f) & (uv.y >= 0.02f) & (uv.y <= 0.28f)) {
                        $if(!hmapValid) {
                            outRgb = make_float3(0.08f, 0.08f, 0.12f);
                        }
                        $elif((uv.x > 0.275f) & (uv.x < 0.285f)) {
                            outRgb = make_float3(0.75f, 0.78f, 0.82f);
                        }
                        $else {
                            $bool isL1 = uv.x >= 0.285f;
                            $float mu = select((uv.x - 0.02f) / 0.255f, (uv.x - 0.285f) / 0.255f, isL1);
                            $float mv = (uv.y - 0.02f) / 0.26f;
                            $uint offX = clamp(cast<uint32_t>(floor(mu * float(kTitanHmapGridDim))), 0u, kTitanHmapGridDim - 1u);
                            $uint offZ = clamp(cast<uint32_t>(floor(mv * float(kTitanHmapGridDim))), 0u, kTitanHmapGridDim - 1u);
                            $uint origX = select(as<uint32_t>(params.HmapOriginCell[0]), as<uint32_t>(params.HmapOriginCell[2]), isL1);
                            $uint origZ = select(as<uint32_t>(params.HmapOriginCell[1]), as<uint32_t>(params.HmapOriginCell[3]), isL1);
                            $uint tx = select(0u, kTitanHmapGridDim, isL1) + ((origX + offX) & (kTitanHmapGridDim - 1u));
                            $uint ty = (origZ + offZ) & (kTitanHmapGridDim - 1u);
                            $float2 hSample = heightClipmap.read(make_uint2(tx, ty)).xy();
                            outRgb = ShadeHeightClipmapSample(hSample.x, hSample.y, refY);
                        };
                    };
                };
                $case(16u) {
                    // cortao: RGBA16_FLOAT Cortao.z ambient occlusion on valid geometry, distinct dark background on sky.
                    $if(depth > 0.f) {
                        $float ao = 1.f;
                        $if(hasCortao) {
                            $float4 c = clampedRead(cortaoTex, p);
                            ao = select(1.f, c.z, c.w > 0.01f);
                        };
                        outRgb = make_float3(ao);
                    }
                    $else {
                        outRgb = skyBg;
                    };
                };
                $case(17u) {
                    // bent_normal: world-space oct-decoded CORTAO bent normal mapped to [0, 1].
                    $if(depth > 0.f) {
                        outRgb = make_float3(0.5f);
                        $if(hasCortao) {
                            $float4 c = clampedRead(cortaoTex, p);
                            $if(c.w > 0.01f) {
                                $float3 bentWorld = UnpackOctNormal(c.xy() * 2.f - 1.f);
                                outRgb = saturate(bentWorld * 0.5f + 0.5f);
                            };
                        };
                    }
                    $else {
                        outRgb = skyBg;
                    };
                };
                $default {
                    outRgb = srgbMain;
                };
            };
            return make_float4(outRgb.x, outRgb.y, outRgb.z, 1.f);
        };
    return compiler::CompileLuisaRasterKernel<TitanDisplayResolveSignature>(target, vs, ps, out, error);
}

}  // namespace

compiler::LuisaComputeShaderDesc<TitanHistogramSignature> TitanLuminanceHistogramShaderDesc() noexcept {
    return {"luciora:titan/luminance_histogram", &CompileLuminanceHistogram};
}

compiler::LuisaComputeShaderDesc<TitanAdaptExposureSignature> TitanAdaptExposureShaderDesc() noexcept {
    return {"luciora:titan/adapt_exposure", &CompileAdaptExposure};
}

compiler::LuisaComputeShaderDesc<TitanBloomSignature> TitanBloomDownsampleShaderDesc() noexcept {
    return {"luciora:titan/bloom_downsample", &CompileBloomDownsample};
}

compiler::LuisaComputeShaderDesc<TitanBloomUpsampleSignature> TitanBloomUpsampleShaderDesc() noexcept {
    return {"luciora:titan/bloom_upsample", &CompileBloomUpsample};
}

compiler::LuisaRasterShaderDesc<TitanDisplayResolveSignature> TitanDisplayResolveShaderDesc() noexcept {
    return {"luciora:titan/display_resolve", &CompileDisplayResolve};
}

}  // namespace luciora::shaders
