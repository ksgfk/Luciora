#include "shader/titan_ao_shaders.h"

#include "builtin_shader_common.h"
#include "compiler/luisa_dsl_compile.h"
#include "shader/titan_pipeline_shaders.h"

#include <algorithm>
#include <cmath>
#include <numbers>

LUISA_STRUCT(luciora::shaders::TitanCortaoPrepassParams,
             InvProj, InvViewRot, ScreenWidth, ScreenHeight, FrameIndex, Pad){};
LUISA_STRUCT(luciora::shaders::TitanCortaoMipParams,
             InvProj, SrcWidth, SrcHeight, DstWidth, DstHeight, MipLevel, Pad){};
LUISA_STRUCT(luciora::shaders::TitanCortaoMainParams,
             Proj, InvProj, InvViewRot, ScreenWidth, ScreenHeight, FrameIndex, MaxMipLevel, RadiusM, Pad){};
LUISA_STRUCT(luciora::shaders::TitanCortaoFilterParams,
             ScreenWidth, ScreenHeight, Pad){};
LUISA_STRUCT(luciora::shaders::TitanCortaoTemporalParams,
             InvProj, PrevInvProj, InvViewRot, PrevViewRot, PrevCameraDelta,
             JitterUvDelta, RadiusM, ScreenWidth, ScreenHeight, HasTemporalHistory, Pad){};

namespace luciora::shaders {
namespace {

using namespace luisa::compute;  // NOLINT(google-build-using-namespace)

constexpr float kPi = std::numbers::pi_v<float>;
constexpr float kGoldenAngle = 2.39996323f;
constexpr float kMaxHistoryFramesF = static_cast<float>(kTitanCortaoMaxHistoryFrames);
constexpr uint32_t kFilterTileDim = 16u;
constexpr uint32_t kFilterApron = 2u;
constexpr uint32_t kFilterLdsDim = kFilterTileDim + kFilterApron * 2u;
constexpr uint32_t kFilterLdsCount = kFilterLdsDim * kFilterLdsDim;

Float2 OctEncode01(const Float3& nRaw) {
    $float3 n = nRaw / luisa::compute::max(abs(nRaw.x) + abs(nRaw.y) + abs(nRaw.z), 1e-6f);
    $float2 e = n.xy();
    $if(n.z < 0.f) {
        $float ox = (1.f - abs(e.y)) * select(-1.f, 1.f, e.x >= 0.f);
        $float oy = (1.f - abs(e.x)) * select(-1.f, 1.f, e.y >= 0.f);
        e = make_float2(ox, oy);
    };
    return saturate(e * 0.5f + 0.5f);
}

Float3 UnpackOctNormal(const Float2& e) {
    $float3 v = make_float3(e.x, e.y, 1.f - abs(e.x) - abs(e.y));
    $float t = luisa::compute::max(-v.z, 0.f);
    return normalize(make_float3(
        v.x + select(t, -t, v.x >= 0.f),
        v.y + select(t, -t, v.y >= 0.f),
        v.z));
}

Float3 DecodeOct16(const UInt& x, const UInt& y) {
    $float ox = (cast<float>(x) / 65535.f) * 2.f - 1.f;
    $float oy = (cast<float>(y) / 65535.f) * 2.f - 1.f;
    return UnpackOctNormal(make_float2(ox, oy));
}

Float3 DecodeOct8Packed(const UInt& packed) {
    $float ox = (cast<float>(packed & 255u) / 255.f) * 2.f - 1.f;
    $float oy = (cast<float>((packed >> 8u) & 255u) / 255.f) * 2.f - 1.f;
    return UnpackOctNormal(make_float2(ox, oy));
}

Float3 WorldToViewDir(const Float4x4& invRot, const Float3& worldDir) {
    // invRot columns equal viewRot rows because viewRot is orthonormal.
    return normalize(make_float3(
        dot(invRot[0].xyz(), worldDir),
        dot(invRot[1].xyz(), worldDir),
        dot(invRot[2].xyz(), worldDir)));
}

Float UnpackViewZ(const UInt& packed) {
    return as<float>(((packed >> 10u) << 9u) | (1u << 8u));
}

Float3 UnpackNormal55(const UInt& packed) {
    $float ox = (cast<float>(packed & 31u) * (1.f / 31.f)) * 2.f - 1.f;
    $float oy = (cast<float>((packed >> 5u) & 31u) * (1.f / 31.f)) * 2.f - 1.f;
    return UnpackOctNormal(make_float2(ox, oy));
}

UInt PackViewZN55(const Float& viewZ, const Float3& nView) {
    $float clampedZ = clamp(viewZ, 1e-3f, 65536.f);
    $uint zBits = (as<uint32_t>(clampedZ) >> 9u) & 0x3FFFFFu;
    $float2 oct = OctEncode01(nView);
    $uint nx5 = cast<uint32_t>(clamp(floor(oct.x * 31.f + 0.5f), 0.f, 31.f));
    $uint ny5 = cast<uint32_t>(clamp(floor(oct.y * 31.f + 0.5f), 0.f, 31.f));
    return (zBits << 10u) | nx5 | (ny5 << 5u);
}

// Reconstructs view-space position along the pixel ray by intersecting the inverse-projected
// homogeneous pixel ray with the z = -viewZ plane (exact under view-bobbing translation/rotation and jitter).
Float3 ReconstructViewPos(const Float4x4& invProj, const Float2& uv, const Float& viewZ) {
    $float2 ndc = uv * 2.f - 1.f;
    $float4 a = invProj[0] * ndc.x + invProj[1] * ndc.y + invProj[3];
    $float4 b = invProj[2];
    $float denom = b.z + viewZ * b.w;
    $float safeDenom = select(denom, select(-1e-6f, 1e-6f, denom >= 0.f), abs(denom) < 1e-6f);
    $float zNdc = -(a.z + viewZ * a.w) / safeDenom;
    $float4 pH = a + b * zNdc;
    $float safeW = select(pH.w, select(-1e-6f, 1e-6f, pH.w >= 0.f), abs(pH.w) < 1e-6f);
    return pH.xyz() / safeW;
}

// Reconstructs the unit forward view-space ray direction through uv by differencing two finite
// NDC depths along the inverse-projected pixel ray (exact under view-bobbing translation/rotation,
// subpixel jitter, and orthographic projections).
Float3 ReconstructViewRayDir(const Float4x4& invProj, const Float2& uv) {
    $float2 ndc = uv * 2.f - 1.f;
    $float4 a = invProj[0] * ndc.x + invProj[1] * ndc.y + invProj[3];
    $float4 b = invProj[2];
    $float4 hNear = a + b;
    $float4 hFar = a + b * 0.05f;
    $float wNear = select(hNear.w, select(-1e-6f, 1e-6f, hNear.w >= 0.f), abs(hNear.w) < 1e-6f);
    $float wFar = select(hFar.w, select(-1e-6f, 1e-6f, hFar.w >= 0.f), abs(hFar.w) < 1e-6f);
    return normalize(hFar.xyz() / wFar - hNear.xyz() / wNear);
}

Float InterleavedGradientNoise(const UInt2& px) {
    return fract(52.9829189f * fract(dot(make_float2(px), make_float2(0.06711056f, 0.00583715f))));
}

Float2 EncodeSpheremap(const Float3& d) {
    $float denom = sqrt(luisa::compute::max(2.f * d.z + 2.f, 1e-4f));
    $float2 f = d.xy() / denom;
    return clamp(f * 0.5f + 0.5f, make_float2(0.f), make_float2(0.999999f));
}

Float3 DecodeSpheremap(const Float2& uv) {
    $float2 f = uv * 2.f - 1.f;
    $float r2Raw = dot(f, f);
    $float scale = select(1.f, sqrt(0.999f / luisa::compute::max(r2Raw, 1e-6f)), r2Raw > 0.999f);
    f *= scale;
    $float r2 = dot(f, f);
    $float s = sqrt(luisa::compute::max(1.f - r2, 0.f));
    return make_float3(2.f * f.x * s, 2.f * f.y * s, 1.f - 2.f * r2);
}

UInt PackRgba8(const Float4& v) {
    $uint r = cast<uint32_t>(clamp(floor(saturate(v.x) * 255.f + 0.5f), 0.f, 255.f));
    $uint g = cast<uint32_t>(clamp(floor(saturate(v.y) * 255.f + 0.5f), 0.f, 255.f));
    $uint b = cast<uint32_t>(clamp(floor(saturate(v.z) * 255.f + 0.5f), 0.f, 255.f));
    $uint a = cast<uint32_t>(clamp(floor(saturate(v.w) * 255.f + 0.5f), 0.f, 255.f));
    return r | (g << 8u) | (b << 16u) | (a << 24u);
}

Float4 UnpackRgba8(const UInt& word) {
    return make_float4(
        cast<float>(word & 255u) * (1.f / 255.f),
        cast<float>((word >> 8u) & 255u) * (1.f / 255.f),
        cast<float>((word >> 16u) & 255u) * (1.f / 255.f),
        cast<float>((word >> 24u) & 255u) * (1.f / 255.f));
}

bool CompileTitanCortaoLut(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel3D kernel = [](VolumeVar<uint32_t> lutOut) {
        set_block_size(8u, 8u, 1u);
        $uint3 id = dispatch_id();
        $if((id.x < kTitanCortaoLutWidth) & (id.y < kTitanCortaoLutHeight) & (id.z < kTitanCortaoLutSlices)) {
            $float2 uv = (make_float2(id.xy()) + 0.5f) * (1.f / static_cast<float>(kTitanCortaoLutWidth));
            $float3 occluderDir = DecodeSpheremap(uv);
            $float sinAlpha = (cast<float>(id.z) + 0.5f) * (1.f / static_cast<float>(kTitanCortaoLutSlices));
            $float cosAlpha = sqrt(luisa::compute::max(1.f - sinAlpha * sinAlpha, 0.f));

            $uint mask = 0u;
            for (uint32_t k = 0u; k < 32u; ++k) {
                const float rk = std::sqrt((static_cast<float>(k) + 0.5f) * (1.0f / 32.0f));
                const float phik = static_cast<float>(k) * kGoldenAngle;
                const float rx = rk * std::cos(phik);
                const float ry = rk * std::sin(phik);
                const float rz = std::sqrt(std::max(1.0f - rk * rk, 0.0f));
                $float d = dot(make_float3(rx, ry, rz), occluderDir);
                mask = mask | select(0u, 1u << k, d >= cosAlpha);
            }
            lutOut.write(id, make_uint4(mask, 0u, 0u, 0u));
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanCortaoLutSignature>(target, kernel, out, error);
}

bool CompileTitanCortaoPrepass(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel2D kernel = [](const Var<TitanCortaoPrepassParams>& params,
                         ImageVar<uint32_t> gbufferB,
                         ImageVar<uint32_t> gbufferC,
                         ImageVar<float> mainDepth,
                         ImageVar<uint32_t> packedOut) {
        set_block_size(8u, 8u, 1u);
        auto loadMat4 = MakeLoadMat4Callable();
        $uint2 px = dispatch_id().xy();
        $if((px.x < params.ScreenWidth) & (px.y < params.ScreenHeight)) {
            $float depth = mainDepth.read(px).x;
            $uint flags = (gbufferC.read(px).y >> 4u) & 0xFu;
            $uint packed = 0u;
            $if((depth > 0.f) & ((flags & kTitanSurfaceValid) != 0u)) {
                $float2 uv = (make_float2(px) + 0.5f) /
                             make_float2(cast<float>(params.ScreenWidth), cast<float>(params.ScreenHeight));
                $float2 ndc = uv * 2.f - 1.f;
                $float4x4 invProj = loadMat4(params.InvProj);
                $float4x4 invRot = loadMat4(params.InvViewRot);
                $float4 viewPosH = invProj * make_float4(ndc.x, ndc.y, depth, 1.f);
                $float3 viewPos = viewPosH.xyz() / luisa::compute::max(abs(viewPosH.w), 1e-6f);
                $float3 nGeomWorld = DecodeOct8Packed(gbufferB.read(px).z);
                $float3 nGeomView = WorldToViewDir(invRot, nGeomWorld);
                packed = PackViewZN55(-viewPos.z, nGeomView);
            };
            packedOut.write(px, make_uint4(packed, 0u, 0u, 0u));
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanCortaoPrepassSignature>(target, kernel, out, error);
}

bool CompileTitanCortaoMip(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel2D kernel = [](const Var<TitanCortaoMipParams>& params,
                         ImageVar<uint32_t> srcMip,
                         ImageVar<uint32_t> dstMip) {
        set_block_size(8u, 8u, 1u);
        auto loadMat4 = MakeLoadMat4Callable();
        $uint2 dstPx = dispatch_id().xy();
        $if((dstPx.x < params.DstWidth) & (dstPx.y < params.DstHeight)) {
            $float2 dstSizeF = make_float2(cast<float>(params.DstWidth), cast<float>(params.DstHeight));
            $float2 srcSizeF = make_float2(cast<float>(params.SrcWidth), cast<float>(params.SrcHeight));
            $float2 invSrcSize = 1.f / srcSizeF;
            $float2 dstUv = (make_float2(dstPx) + 0.5f) / dstSizeF;
            $float2 srcCoordF = luisa::compute::max(dstUv * srcSizeF - 0.5f, make_float2(0.f));

            $uint2 s0 = make_uint2(
                luisa::compute::min(cast<uint32_t>(floor(srcCoordF.x)), params.SrcWidth - 1u),
                luisa::compute::min(cast<uint32_t>(floor(srcCoordF.y)), params.SrcHeight - 1u));
            $uint2 s1 = make_uint2(
                luisa::compute::min(s0.x + 1u, params.SrcWidth - 1u),
                luisa::compute::min(s0.y + 1u, params.SrcHeight - 1u));
            $float2 f = saturate(srcCoordF - make_float2(s0));

            $uint p00 = srcMip.read(make_uint2(s0.x, s0.y)).x;
            $uint p10 = srcMip.read(make_uint2(s1.x, s0.y)).x;
            $uint p01 = srcMip.read(make_uint2(s0.x, s1.y)).x;
            $uint p11 = srcMip.read(make_uint2(s1.x, s1.y)).x;

            // Emit 0u on sky borders, normal creases, or non-coplanar depth cliffs so CortaoMain
            // falls back to an exact mip0 read instead of floating a coarse surflet in mid-air.
            $uint outPacked = 0u;
            $if((p00 != 0u) & (p10 != 0u) & (p01 != 0u) & (p11 != 0u)) {
                $float3 n00 = UnpackNormal55(p00);
                $float3 n10 = UnpackNormal55(p10);
                $float3 n01 = UnpackNormal55(p01);
                $float3 n11 = UnpackNormal55(p11);
                $bool normalsOk = (dot(n00, n10) > 0.85f) &
                                  (dot(n00, n01) > 0.85f) &
                                  (dot(n00, n11) > 0.85f);
                $if(normalsOk) {
                    $float z00 = UnpackViewZ(p00);
                    $float z10 = UnpackViewZ(p10);
                    $float z01 = UnpackViewZ(p01);
                    $float z11 = UnpackViewZ(p11);
                    $float4x4 invProj = loadMat4(params.InvProj);

                    $float3 q00 = ReconstructViewPos(invProj, (make_float2(cast<float>(s0.x), cast<float>(s0.y)) + 0.5f) * invSrcSize, z00);
                    $float3 q10 = ReconstructViewPos(invProj, (make_float2(cast<float>(s1.x), cast<float>(s0.y)) + 0.5f) * invSrcSize, z10);
                    $float3 q01 = ReconstructViewPos(invProj, (make_float2(cast<float>(s0.x), cast<float>(s1.y)) + 0.5f) * invSrcSize, z01);
                    $float3 q11 = ReconstructViewPos(invProj, (make_float2(cast<float>(s1.x), cast<float>(s1.y)) + 0.5f) * invSrcSize, z11);

                    $float3 nAvg = normalize(n00 + n10 + n01 + n11);
                    $float zAvg = 0.25f * (z00 + z10 + z01 + z11);
                    $float3 d10 = q10 - q00;
                    $float3 d01 = q01 - q00;
                    $float3 d11 = q11 - q00;
                    $float baseTol = luisa::compute::max(0.02f, 0.015f * zAvg);
                    $bool coplanarOk = (abs(dot(nAvg, d10)) <= baseTol + 0.08f * length(d10)) &
                                       (abs(dot(nAvg, d01)) <= baseTol + 0.08f * length(d01)) &
                                       (abs(dot(nAvg, d11)) <= baseTol + 0.08f * length(d11));
                    $if(coplanarOk) {
                        $float iz00 = 1.f / z00;
                        $float iz10 = 1.f / z10;
                        $float iz01 = 1.f / z01;
                        $float iz11 = 1.f / z11;
                        $float izDst = lerp(lerp(iz00, iz10, f.x), lerp(iz01, iz11, f.x), f.y);
                        $float zDst = clamp(1.f / luisa::compute::max(izDst, 1e-6f), 1e-3f, 65536.f);
                        outPacked = PackViewZN55(zDst, nAvg);
                    };
                };
            };
            dstMip.write(dstPx, make_uint4(outPacked, 0u, 0u, 0u));
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanCortaoMipSignature>(target, kernel, out, error);
}

template <uint32_t kSamples>
bool CompileTitanCortaoMain(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel2D kernel = [](const Var<TitanCortaoMainParams>& params,
                         ImageVar<uint32_t> mip0,
                         ImageVar<uint32_t> mip1,
                         ImageVar<uint32_t> mip2,
                         ImageVar<uint32_t> mip3,
                         ImageVar<uint32_t> mip4,
                         ImageVar<uint32_t> mip5,
                         ImageVar<uint32_t> gbufferB,
                         ImageVar<uint32_t> gbufferC,
                         ImageVar<float> mainDepth,
                         VolumeVar<uint32_t> occluderLut,
                         ImageVar<float> cortaoOut) {
        set_block_size(8u, 8u, 1u);
        auto loadMat4 = MakeLoadMat4Callable();
        $uint2 px = dispatch_id().xy();
        $if((px.x < params.ScreenWidth) & (px.y < params.ScreenHeight)) {
            $float depth = mainDepth.read(px).x;
            $uint flags = (gbufferC.read(px).y >> 4u) & 0xFu;
            $float4 result = make_float4(0.5f, 0.5f, 1.f, 0.f);
            $if((depth > 0.f) & ((flags & kTitanSurfaceValid) != 0u)) {
                $float2 screenF = make_float2(cast<float>(params.ScreenWidth), cast<float>(params.ScreenHeight));
                $float2 invScreen = 1.f / screenF;
                $float2 curUv = (make_float2(px) + 0.5f) * invScreen;
                $float2 ndc = curUv * 2.f - 1.f;

                $float4x4 proj = loadMat4(params.Proj);
                $float4x4 invProj = loadMat4(params.InvProj);
                $float4x4 invRot = loadMat4(params.InvViewRot);

                $float4 pH = invProj * make_float4(ndc.x, ndc.y, depth, 1.f);
                $float3 P = pH.xyz() / luisa::compute::max(abs(pH.w), 1e-6f);
                $float viewZ = clamp(-P.z, 1e-3f, 65536.f);

                $uint4 gb = gbufferB.read(px);
                $float3 nWorld = DecodeOct16(gb.x, gb.y);
                $float3 nGeomWorld = DecodeOct8Packed(gb.z);

                // Clamp hemisphere normal tilt against geometric face normal to prevent LabPBR self-occlusion.
                $float nDotG = dot(nWorld, nGeomWorld);
                $float3 nRecvWorld = nWorld;
                $if(nDotG < 0.55f) {
                    $float3 tang = nWorld - nGeomWorld * nDotG;
                    $float tangLenSq = dot(tang, tang);
                    $float sinLimit = sqrt(1.f - 0.55f * 0.55f);
                    $float3 fallback = nGeomWorld;
                    $float3 clamped = normalize(nGeomWorld * 0.55f + tang * (sinLimit / sqrt(luisa::compute::max(tangLenSq, 1e-8f))));
                    nRecvWorld = select(fallback, clamped, tangLenSq > 1e-6f);
                };

                $float3 nView = WorldToViewDir(invRot, nRecvWorld);
                $float3 nGeomView = WorldToViewDir(invRot, nGeomWorld);
                $float ign = InterleavedGradientNoise(px);
                $uint frameMod = params.FrameIndex & 63u;
                $float phiTemporal = fract(cast<float>(frameMod) * 0.754877666f);
                $float radTemporal = fract(cast<float>(frameMod) * 0.569840291f);
                $float rotPhi = fract(ign + phiTemporal) * (2.f * kPi);
                $float radJitter = clamp(fract(ign * 1.61803399f + radTemporal), 0.05f, 0.95f);

                $float3 upRef = select(make_float3(0.f, 0.f, 1.f), make_float3(1.f, 0.f, 0.f), abs(nView.z) > 0.9f);
                $float3 baseT = normalize(cross(upRef, nView));
                $float3 baseB = cross(nView, baseT);
                $float cPhi = cos(rotPhi);
                $float sPhi = sin(rotPhi);
                $float3 tView = baseT * cPhi + baseB * sPhi;
                $float3 bView = baseB * cPhi - baseT * sPhi;

                $float projY = luisa::compute::max(abs(proj[1].y), 1e-4f);
                $float pxPerMeterFactor = 0.5f * projY * screenF.y;
                $float metersPerPxFactor = 2.f / (projY * screenF.y);
                $float minDim = luisa::compute::min(screenF.x, screenF.y);
                $float maxRadiusPx = luisa::compute::min(
                    (params.RadiusM / luisa::compute::max(viewZ, 0.1f)) * pxPerMeterFactor,
                    0.20f * minDim);
                $float effRadiusM = luisa::compute::max(0.25f, maxRadiusPx * metersPerPxFactor * viewZ);
                $float invEffRadiusM = 1.f / effRadiusM;

                $uint2 baseSize = make_uint2(params.ScreenWidth, params.ScreenHeight);
                $uint rayBits = 0u;
                $if(maxRadiusPx >= 1.f) {
                    constexpr float kInvSamples = 1.0f / static_cast<float>(kSamples);
                    for (uint32_t i = 0u; i < kSamples; ++i) {
                        $float u = (cast<float>(i) + radJitter) * kInvSamples;
                        $float theta = rotPhi + static_cast<float>(i) * kGoldenAngle;
                        $float rPx = maxRadiusPx * (u * u);
                        $float2 sampleUv = curUv + make_float2(cos(theta), sin(theta)) * (rPx * invScreen);
                        $bool inBounds = (sampleUv.x >= 0.f) & (sampleUv.x < 1.f) &
                                         (sampleUv.y >= 0.f) & (sampleUv.y < 1.f);
                        $if(inBounds) {
                            $float rhoPx = 2.f * maxRadiusPx * sqrt((u * u * u) * kInvSamples);
                            $int mipI = luisa::compute::max(0, cast<int32_t>(floor(log2(luisa::compute::max(rPx * 0.125f, 1.f)))));
                            $uint mip = luisa::compute::min(cast<uint32_t>(mipI), params.MaxMipLevel);
                            $uint2 mipSize = luisa::compute::max(make_uint2(1u), baseSize >> mip);
                            $uint2 mipCoord = clamp(make_uint2(floor(sampleUv * make_float2(mipSize))),
                                                    make_uint2(0u), mipSize - 1u);
                            $uint packed = 0u;
                            $switch(mip) {
                                $case(0u) { packed = mip0.read(mipCoord).x; };
                                $case(1u) { packed = mip1.read(mipCoord).x; };
                                $case(2u) { packed = mip2.read(mipCoord).x; };
                                $case(3u) { packed = mip3.read(mipCoord).x; };
                                $case(4u) { packed = mip4.read(mipCoord).x; };
                                $default { packed = mip5.read(mipCoord).x; };
                            };

                            $uint effMip = mip;
                            $uint2 effCoord = mipCoord;
                            $uint2 effSize = mipSize;
                            $bool fellBack = false;
                            $if((mip > 0u) & (packed == 0u)) {
                                effMip = 0u;
                                effCoord = clamp(make_uint2(floor(sampleUv * screenF)), make_uint2(0u), baseSize - 1u);
                                effSize = baseSize;
                                packed = mip0.read(effCoord).x;
                                fellBack = true;
                            };

                            $bool isSelf = (effMip == 0u) & (effCoord.x == px.x) & (effCoord.y == px.y);
                            $if((packed != 0u) & !isSelf) {
                                $float sampleViewZ = UnpackViewZ(packed);
                                $float3 sampleNView = UnpackNormal55(packed);

                                $float2 sampleCenterUv = (make_float2(effCoord) + 0.5f) / make_float2(effSize);
                                $float3 Q = ReconstructViewPos(invProj, sampleCenterUv, sampleViewZ);

                                $float3 rawDelta = Q - P;
                                $float rawDist = length(rawDelta);
                                $float planeH = dot(rawDelta, nGeomView);
                                $float nAlign = dot(sampleNView, nGeomView);
                                $float coplanarThresh = luisa::compute::max(0.02f, 0.008f * viewZ + 0.015f * rawDist);
                                $bool coplanar = (planeH < coplanarThresh) & (nAlign > 0.90f);
                                $if((rawDist > 1e-4f) & !coplanar) {
                                    $float3 rawDir = rawDelta / rawDist;
                                    $float facingReceiver = dot(sampleNView, -rawDir);
                                    $float effRhoPx = select(rhoPx, luisa::compute::min(rhoPx, 1.5f), fellBack & (facingReceiver < -0.1f));

                                    $float pxSizeAtQ = sampleViewZ * metersPerPxFactor;
                                    $float3 viewQ = -ReconstructViewRayDir(invProj, sampleCenterUv);
                                    $float slopeComp = luisa::compute::min(
                                        1.f / sqrt(luisa::compute::max(abs(dot(sampleNView, viewQ)), 0.16f)),
                                        2.5f);
                                    $float normD = rawDist * invEffRadiusM;
                                    $float falloff = saturate(1.f - normD * normD);
                                    $float surfletR = effRhoPx * pxSizeAtQ * slopeComp * falloff;

                                    $float frontWeight = saturate((facingReceiver + 0.15f) * (1.f / 0.17f));
                                    $float pushScale = select(0.35f, 1.05f, nAlign > 0.90f);
                                    $float3 qAdj = Q - sampleNView * (surfletR * pushScale * frontWeight);
                                    $float3 delta = qAdj - P;
                                    $float dist = length(delta);

                                    $if((surfletR > 1e-4f) & (dist > 1e-4f)) {
                                        $float3 dirView = delta / dist;
                                        $float3 tDir = make_float3(dot(dirView, tView), dot(dirView, bView), dot(dirView, nView));
                                        $float sinAlpha = clamp(surfletR / luisa::compute::max(dist, surfletR), 0.f, 0.999f);
                                        $if((tDir.z > -sinAlpha) & (sinAlpha >= (0.25f / 16.f))) {
                                            $float2 lutUv = EncodeSpheremap(tDir);
                                            $uint ix = luisa::compute::min(cast<uint32_t>(floor(lutUv.x * 24.f)), 23u);
                                            $uint iy = luisa::compute::min(cast<uint32_t>(floor(lutUv.y * 24.f)), 23u);
                                            $uint iz = luisa::compute::min(cast<uint32_t>(floor(sinAlpha * 16.f)), 15u);
                                            rayBits = rayBits | occluderLut.read(make_uint3(ix, iy, iz)).x;
                                        };
                                    };
                                };
                            };
                        };
                    }
                };

                $float ao = 1.f - cast<float>(popcount(rayBits)) * (1.f / 32.f);
                $float3 sumTangent = make_float3(0.f);
                for (uint32_t k = 0u; k < 32u; ++k) {
                    const float rk = std::sqrt((static_cast<float>(k) + 0.5f) * (1.0f / 32.0f));
                    const float phik = static_cast<float>(k) * kGoldenAngle;
                    const float rx = rk * std::cos(phik);
                    const float ry = rk * std::sin(phik);
                    const float rz = std::sqrt(std::max(1.0f - rk * rk, 0.0f));
                    sumTangent += select(make_float3(0.f), make_float3(rx, ry, rz), (rayBits & (1u << k)) == 0u);
                }
                $float sumLenSq = dot(sumTangent, sumTangent);
                $float3 bTan = select(make_float3(0.f, 0.f, 1.f),
                                      sumTangent * (1.f / sqrt(luisa::compute::max(sumLenSq, 1e-8f))),
                                      (rayBits != 0xFFFFFFFFu) & (sumLenSq > 1e-8f));
                $float3 bentView = normalize(tView * bTan.x + bView * bTan.y + nView * bTan.z);
                $float3 bentWorld = normalize((invRot * make_float4(bentView, 0.f)).xyz());
                $float2 bentOct = OctEncode01(bentWorld);
                result = make_float4(bentOct.x, bentOct.y, saturate(ao), 1.f);
            };
            cortaoOut.write(px, result);
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanCortaoMainSignature>(target, kernel, out, error);
}

bool CompileTitanCortaoFilter(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel2D kernel = [](const Var<TitanCortaoFilterParams>& params,
                         ImageVar<uint32_t> packedMip0,
                         ImageVar<float> cortaoRaw,
                         ImageVar<float> cortaoFiltered) {
        set_block_size(kFilterTileDim, kFilterTileDim, 1u);
        Shared<uint32_t> ldsPacked{kFilterLdsCount};
        Shared<uint32_t> ldsAo{kFilterLdsCount};

        $uint2 local = thread_id().xy();
        $uint2 groupOrigin = block_id().xy() * kFilterTileDim;
        $uint tid = local.y * kFilterTileDim + local.x;
        $int wI = cast<int32_t>(params.ScreenWidth);
        $int hI = cast<int32_t>(params.ScreenHeight);

        for (uint32_t k = 0u; k < 2u; ++k) {
            $uint idx = tid + k * (kFilterTileDim * kFilterTileDim);
            $if(idx < kFilterLdsCount) {
                $uint tx = idx % kFilterLdsDim;
                $uint ty = idx / kFilterLdsDim;
                $int gx = cast<int32_t>(groupOrigin.x) + cast<int32_t>(tx) - static_cast<int32_t>(kFilterApron);
                $int gy = cast<int32_t>(groupOrigin.y) + cast<int32_t>(ty) - static_cast<int32_t>(kFilterApron);
                $bool valid = (gx >= 0) & (gx < wI) & (gy >= 0) & (gy < hI);
                $uint pVal = 0u;
                $uint aVal = PackRgba8(make_float4(0.5f, 0.5f, 1.f, 0.f));
                $if(valid) {
                    $uint2 gp = make_uint2(cast<uint32_t>(gx), cast<uint32_t>(gy));
                    pVal = packedMip0.read(gp).x;
                    aVal = PackRgba8(cortaoRaw.read(gp));
                };
                ldsPacked[idx] = pVal;
                ldsAo[idx] = aVal;
            };
        }
        sync_block();

        $uint2 px = groupOrigin + local;
        $if((px.x < params.ScreenWidth) & (px.y < params.ScreenHeight)) {
            $uint cx = local.x + kFilterApron;
            $uint cy = local.y + kFilterApron;
            $uint cIdx = cy * kFilterLdsDim + cx;
            $uint centerPacked = ldsPacked[cIdx];
            $float4 outVal = make_float4(0.5f, 0.5f, 1.f, 0.f);
            $if(centerPacked != 0u) {
                $float centerZ = UnpackViewZ(centerPacked);
                $float3 centerN = UnpackNormal55(centerPacked);
                $float4 centerAo = UnpackRgba8(ldsAo[cIdx]);
                $float3 centerBent = UnpackOctNormal(centerAo.xy() * 2.f - 1.f);

                auto estimateSlope = [&](int32_t stepX, int32_t stepY) {
                    $uint xPos = cast<uint32_t>(cast<int32_t>(cx) + stepX);
                    $uint yPos = cast<uint32_t>(cast<int32_t>(cy) + stepY);
                    $uint xNeg = cast<uint32_t>(cast<int32_t>(cx) - stepX);
                    $uint yNeg = cast<uint32_t>(cast<int32_t>(cy) - stepY);
                    $uint pPos = ldsPacked[yPos * kFilterLdsDim + xPos];
                    $uint pNeg = ldsPacked[yNeg * kFilterLdsDim + xNeg];
                    $float dPos = select(1e6f, UnpackViewZ(pPos) - centerZ, pPos != 0u);
                    $float dNeg = select(1e6f, centerZ - UnpackViewZ(pNeg), pNeg != 0u);
                    $bool okPos = (pPos != 0u) & (dot(centerN, UnpackNormal55(pPos)) > 0.7f);
                    $bool okNeg = (pNeg != 0u) & (dot(centerN, UnpackNormal55(pNeg)) > 0.7f);
                    $float best = 0.f;
                    $if(okPos & okNeg) {
                        best = select(dNeg, dPos, abs(dPos) <= abs(dNeg));
                    }
                    $elif(okPos) {
                        best = dPos;
                    }
                    $elif(okNeg) {
                        best = dNeg;
                    };
                    $float maxSlope = luisa::compute::max(0.25f * centerZ, 0.05f);
                    return clamp(best, -maxSlope, maxSlope);
                };

                $float dzdx = estimateSlope(1, 0);
                $float dzdy = estimateSlope(0, 1);
                $float invSigmaZ = 1.f / luisa::compute::max(0.03f * centerZ, 0.02f);

                $float aoSum = 0.f;
                $float3 bentSum = make_float3(0.f);
                $float wSum = 0.f;

                constexpr float kInvTwoSigmaS2 = 1.0f / (2.0f * 1.35f * 1.35f);
                for (int32_t oy = -2; oy <= 2; ++oy) {
                    for (int32_t ox = -2; ox <= 2; ++ox) {
                        $uint nx = cast<uint32_t>(cast<int32_t>(cx) + ox);
                        $uint ny = cast<uint32_t>(cast<int32_t>(cy) + oy);
                        $uint nIdx = ny * kFilterLdsDim + nx;
                        $uint nPacked = ldsPacked[nIdx];
                        $float4 nAo = UnpackRgba8(ldsAo[nIdx]);
                        $if((nPacked != 0u) & (nAo.w > 0.01f)) {
                            const float wSpatial = std::exp(-static_cast<float>(ox * ox + oy * oy) * kInvTwoSigmaS2);
                            $float nZ = UnpackViewZ(nPacked);
                            $float expectedZ = centerZ + static_cast<float>(ox) * dzdx + static_cast<float>(oy) * dzdy;
                            $float wDepth = exp(-abs(nZ - expectedZ) * invSigmaZ);
                            $float3 nNorm = UnpackNormal55(nPacked);
                            $float nd = saturate(dot(centerN, nNorm));
                            $float nd2 = nd * nd;
                            $float nd4 = nd2 * nd2;
                            $float wNorm = nd4 * nd4;
                            $float w = wSpatial * wDepth * wNorm;
                            aoSum += nAo.z * w;
                            bentSum += UnpackOctNormal(nAo.xy() * 2.f - 1.f) * w;
                            wSum += w;
                        };
                    }
                }

                $float aoOut = select(centerAo.z, aoSum / luisa::compute::max(wSum, 1e-6f), wSum > 1e-5f);
                $float bentLenSq = dot(bentSum, bentSum);
                $float3 bentOut = select(centerBent,
                                         bentSum * (1.f / sqrt(luisa::compute::max(bentLenSq, 1e-8f))),
                                         (wSum > 1e-5f) & (bentLenSq > 1e-6f));
                $float2 bentOct = OctEncode01(bentOut);
                outVal = make_float4(bentOct.x, bentOct.y, saturate(aoOut), 1.f);
            };
            cortaoFiltered.write(px, outVal);
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanCortaoFilterSignature>(target, kernel, out, error);
}

bool CompileTitanCortaoTemporal(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel2D kernel = [](const Var<TitanCortaoTemporalParams>& params,
                         ImageVar<float> cortaoFiltered,
                         ImageVar<uint32_t> packedMip0,
                         ImageVar<float> velocityBuf,
                         ImageVar<float> prevAoHist,
                         ImageVar<uint32_t> prevDepthHist,
                         ImageVar<float> currAoHist,
                         ImageVar<uint32_t> currDepthHist) {
        set_block_size(8u, 8u, 1u);
        auto loadMat4 = MakeLoadMat4Callable();
        $uint2 px = dispatch_id().xy();
        $if((px.x < params.ScreenWidth) & (px.y < params.ScreenHeight)) {
            $uint curPacked = packedMip0.read(px).x;
            $float4 curAoSample = cortaoFiltered.read(px);
            $float4 outAo = make_float4(0.5f, 0.5f, 1.f, 0.f);
            $uint outDepth = 0u;

            $if((curPacked != 0u) & (curAoSample.w > 0.01f)) {
                outDepth = curPacked;
                $float curZ = UnpackViewZ(curPacked);
                $float3 curN = UnpackNormal55(curPacked);
                $float curAo = curAoSample.z;
                $float3 curBent = UnpackOctNormal(curAoSample.xy() * 2.f - 1.f);

                $float aoOut = curAo;
                $float3 bentOut = curBent;
                $float frameCount = 1.f;

                $if(params.HasTemporalHistory != 0u) {
                    $float2 screenF = make_float2(cast<float>(params.ScreenWidth), cast<float>(params.ScreenHeight));
                    $float2 invScreen = 1.f / screenF;
                    $float2 curUv = (make_float2(px) + 0.5f) * invScreen;
                    $float2 vel = velocityBuf.read(px).xy();
                    $float2 jitterUvDelta = make_float2(params.JitterUvDelta[0], params.JitterUvDelta[1]);
                    $float2 prevUv = curUv - vel + jitterUvDelta;
                    $bool prevInBounds = (prevUv.x >= 0.f) & (prevUv.x < 1.f) &
                                         (prevUv.y >= 0.f) & (prevUv.y < 1.f);
                    $if(prevInBounds) {
                        // Project current pixel depth & normal into previous frame's view space to compensate camera motion.
                        $float4x4 invProj = loadMat4(params.InvProj);
                        $float4x4 prevInvProj = loadMat4(params.PrevInvProj);
                        $float4x4 invRot = loadMat4(params.InvViewRot);
                        $float4x4 prevViewRot = loadMat4(params.PrevViewRot);
                        $float3 prevDelta = make_float3(params.PrevCameraDelta[0], params.PrevCameraDelta[1], params.PrevCameraDelta[2]);
                        $float3 curViewPos = ReconstructViewPos(invProj, curUv, curZ);
                        $float3 worldRelPos = (invRot * make_float4(curViewPos, 0.f)).xyz();
                        $float3 expectedPrevViewPos = (prevViewRot * make_float4(worldRelPos - prevDelta, 1.f)).xyz();
                        $float expectedPrevZ = clamp(-expectedPrevViewPos.z, 1e-3f, 65536.f);
                        $float3 curNWorld = (invRot * make_float4(curN, 0.f)).xyz();
                        $float3 expectedPrevN = normalize((prevViewRot * make_float4(curNWorld, 0.f)).xyz());
                        $float radiusM = luisa::compute::max(params.RadiusM, 0.25f);
                        $float maxPlaneErr = clamp(0.025f * expectedPrevZ, 1e-3f, 0.35f * radiusM);
                        $float maxDepthErr = clamp(0.06f * expectedPrevZ, 2e-3f, 0.85f * radiusM);
                        $float baseSpatialLimit = clamp(0.12f * expectedPrevZ, 5e-3f, 0.95f * radiusM);

                        $float2 prevCoordF = luisa::compute::max(prevUv * screenF - 0.5f, make_float2(0.f));
                        $uint2 p0 = make_uint2(
                            luisa::compute::min(cast<uint32_t>(floor(prevCoordF.x)), params.ScreenWidth - 1u),
                            luisa::compute::min(cast<uint32_t>(floor(prevCoordF.y)), params.ScreenHeight - 1u));
                        $uint2 p1 = make_uint2(
                            luisa::compute::min(p0.x + 1u, params.ScreenWidth - 1u),
                            luisa::compute::min(p0.y + 1u, params.ScreenHeight - 1u));
                        $float2 f = saturate(prevCoordF - make_float2(p0));

                        $float validWSum = 0.f;
                        $float histAoSum = 0.f;
                        $float3 histBentSum = make_float3(0.f);
                        $float histFramesSum = 0.f;

                        auto accumTap = [&](const UInt& tx, const UInt& ty, const Float& wBilin) {
                            $uint2 tapPx = make_uint2(tx, ty);
                            $uint pPacked = prevDepthHist.read(tapPx).x;
                            $float4 pSample = prevAoHist.read(tapPx);
                            $if((pPacked != 0u) & (pSample.w > 0.01f)) {
                                $float pZ = UnpackViewZ(pPacked);
                                $float3 pN = UnpackNormal55(pPacked);
                                $float2 tapUv = (make_float2(tapPx) + 0.5f) * invScreen;
                                $float3 pViewPos = ReconstructViewPos(prevInvProj, tapUv, pZ);
                                $float3 tapAtExpZ = ReconstructViewPos(prevInvProj, tapUv, expectedPrevZ);
                                $float3 tapRayDir = ReconstructViewRayDir(prevInvProj, tapUv);
                                $float rayDotN = dot(tapRayDir, expectedPrevN);
                                $float safeRayDotN = select(rayDotN, select(-0.2f, 0.2f, rayDotN >= 0.f), abs(rayDotN) < 0.2f);
                                $float3 tapScreenOffset = tapAtExpZ - expectedPrevViewPos;
                                $float rayPlaneStep = -dot(tapScreenOffset, expectedPrevN) / safeRayDotN;
                                $float expectedTapZ = luisa::compute::max(1e-3f, expectedPrevZ - rayPlaneStep * tapRayDir.z);
                                $float predDepthErr = abs(pZ - expectedTapZ);
                                $float3 spatialDelta = pViewPos - expectedPrevViewPos;
                                $float planeErr = abs(dot(spatialDelta, expectedPrevN));
                                $float maxSpatialDist = baseSpatialLimit + 3.2f * length(tapScreenOffset);
                                $if((predDepthErr < maxDepthErr) & (planeErr < maxPlaneErr) &
                                    (length(spatialDelta) < maxSpatialDist) & (dot(pN, expectedPrevN) > 0.7f)) {
                                    $float depthRatio = predDepthErr / maxDepthErr;
                                    $float planeRatio = planeErr / maxPlaneErr;
                                    $float w = wBilin * exp(-planeRatio * planeRatio * 3.f - depthRatio * depthRatio * 2.f);
                                    validWSum += w;
                                    histAoSum += pSample.z * w;
                                    histBentSum += UnpackOctNormal(pSample.xy() * 2.f - 1.f) * w;
                                    histFramesSum += clamp(pSample.w * kMaxHistoryFramesF, 1.f, kMaxHistoryFramesF) * w;
                                };
                            };
                        };
                        accumTap(p0.x, p0.y, (1.f - f.x) * (1.f - f.y));
                        accumTap(p1.x, p0.y, f.x * (1.f - f.y));
                        accumTap(p0.x, p1.y, (1.f - f.x) * f.y);
                        accumTap(p1.x, p1.y, f.x * f.y);

                        $if(validWSum > 1e-3f) {
                            $float invW = 1.f / validWSum;
                            $float histConfidence = saturate(validWSum);
                            $float prevAoVal = histAoSum * invW;
                            $float3 prevBent = normalize(histBentSum + curBent * 1e-4f);
                            $float prevFrames = (histFramesSum * invW) * histConfidence;

                            $float boxMin = curAo;
                            $float boxMax = curAo;
                            $int wI = cast<int32_t>(params.ScreenWidth) - 1;
                            $int hI = cast<int32_t>(params.ScreenHeight) - 1;
                            for (int32_t oy = -1; oy <= 1; ++oy) {
                                for (int32_t ox = -1; ox <= 1; ++ox) {
                                    if (ox == 0 && oy == 0) continue;
                                    $int nx = clamp(cast<int32_t>(px.x) + ox, 0, wI);
                                    $int ny = clamp(cast<int32_t>(px.y) + oy, 0, hI);
                                    $float4 ns = cortaoFiltered.read(make_uint2(cast<uint32_t>(nx), cast<uint32_t>(ny)));
                                    $if(ns.w > 0.01f) {
                                        boxMin = luisa::compute::min(boxMin, ns.z);
                                        boxMax = luisa::compute::max(boxMax, ns.z);
                                    };
                                }
                            }
                            $float velPx = length(vel * screenF);
                            $float margin = lerp(0.08f, 0.03f, saturate(velPx * 0.25f));
                            $float histAo = clamp(prevAoVal,
                                                  luisa::compute::max(0.f, boxMin - margin),
                                                  luisa::compute::min(1.f, boxMax + margin));
                            frameCount = clamp(prevFrames + 1.f, 1.f, kMaxHistoryFramesF);
                            $float alpha = 1.f / frameCount;
                            constexpr float kMinHalfStep = 1.0f / 1024.0f;
                            // Global min L_inf Jacobian of OctEncode01 on S^2 is 1/(6*sqrt(2)) ~= 0.11785 at
                            // |n| = (1,1,1)/sqrt(3), while max binary16 half-ULP on [0,1] is 1/4096; 1/320 > 6*sqrt(2)/4096
                            // guarantees >= 1 fp16 octahedral ULP progress per frame without seam/fold special cases.
                            constexpr float kMinBentStep = 1.0f / 320.0f;
                            $float aoDiff = curAo - histAo;
                            $float aoStep = aoDiff * alpha;
                            aoOut = histAo + select(aoStep, clamp(aoDiff, -kMinHalfStep, kMinHalfStep), abs(aoStep) < kMinHalfStep);
                            $float3 bentDiff = curBent - prevBent;
                            $float bentDiffLen = length(bentDiff);
                            $float3 bentStep = select(
                                bentDiff * alpha,
                                bentDiff * (kMinBentStep / luisa::compute::max(bentDiffLen, 1e-6f)),
                                (bentDiffLen * alpha) < kMinBentStep);
                            bentOut = select(normalize(prevBent + bentStep), curBent, bentDiffLen <= kMinBentStep);
                        };
                    };
                };

                $float2 bentOct = OctEncode01(bentOut);
                outAo = make_float4(bentOct.x, bentOct.y, saturate(aoOut), saturate(frameCount * (1.f / kMaxHistoryFramesF)));
            };
            currAoHist.write(px, outAo);
            currDepthHist.write(px, make_uint4(outDepth, 0u, 0u, 0u));
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanCortaoTemporalSignature>(target, kernel, out, error);
}

}  // namespace

compiler::LuisaComputeShaderDesc<TitanCortaoLutSignature> TitanCortaoLutShaderDesc() noexcept {
    return {"luciora:titan/cortao_lut", &CompileTitanCortaoLut};
}

compiler::LuisaComputeShaderDesc<TitanCortaoPrepassSignature> TitanCortaoPrepassShaderDesc() noexcept {
    return {"luciora:titan/cortao_prepass", &CompileTitanCortaoPrepass};
}

compiler::LuisaComputeShaderDesc<TitanCortaoMipSignature> TitanCortaoMipShaderDesc() noexcept {
    return {"luciora:titan/cortao_mip", &CompileTitanCortaoMip};
}

compiler::LuisaComputeShaderDesc<TitanCortaoMainSignature> TitanCortaoMainShaderDesc(uint32_t sampleCount) noexcept {
    if (sampleCount <= 8u) {
        return {"luciora:titan/cortao_main_8", &CompileTitanCortaoMain<8u>};
    }
    if (sampleCount >= 16u) {
        return {"luciora:titan/cortao_main_16", &CompileTitanCortaoMain<16u>};
    }
    return {"luciora:titan/cortao_main_12", &CompileTitanCortaoMain<12u>};
}

compiler::LuisaComputeShaderDesc<TitanCortaoFilterSignature> TitanCortaoFilterShaderDesc() noexcept {
    return {"luciora:titan/cortao_filter", &CompileTitanCortaoFilter};
}

compiler::LuisaComputeShaderDesc<TitanCortaoTemporalSignature> TitanCortaoTemporalShaderDesc() noexcept {
    return {"luciora:titan/cortao_temporal", &CompileTitanCortaoTemporal};
}

}  // namespace luciora::shaders
