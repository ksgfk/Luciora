#include "shader/titan_lighting_shaders.h"

#include "builtin_shader_common.h"
#include "compiler/luisa_dsl_compile.h"
#include "shader/titan_pipeline_shaders.h"

#include <numbers>

LUISA_STRUCT(luciora::shaders::TitanLightingParams,
             InvProj, InvViewRot, SunDir, SunIntensity, MoonDir, MoonIntensity,
             SkyBaseColor, RainLevel, ThunderLevel, Turbidity, AerialMaxDistM,
             TimeSeconds, ScreenWidth, ScreenHeight, DimensionFlags, CameraMedium,
             PlanetRadiusKm, AtmosphereRadiusKm, CameraAltitudeKm, HasEnv,
             VsmLightRight, VsmLightUp, VsmOuterRadius, VsmFlags, VsmCamRelZOrigin, VsmZHalfExtent){};

namespace luciora::shaders {
namespace {

using namespace luisa::compute;  // NOLINT(google-build-using-namespace)

constexpr float kPi = std::numbers::pi_v<float>;
constexpr uint32_t kDimOverworld = 1u << 1u;
constexpr uint32_t kDimNether = 1u << 2u;
constexpr uint32_t kDimEnd = 1u << 3u;

Float3 UnpackOctNormal(const Float2& e) {
    $float3 v = make_float3(e.x, e.y, 1.f - abs(e.x) - abs(e.y));
    $float t = luisa::compute::max(-v.z, 0.f);
    return normalize(make_float3(
        v.x + select(t, -t, v.x >= 0.f),
        v.y + select(t, -t, v.y >= 0.f),
        v.z));
}

Float HalfBitsToFloat(const UInt& h) {
    $uint sign = (h & 0x8000u) << 16u;
    $uint expBits = (h >> 10u) & 0x1Fu;
    $uint mant = h & 0x03FFu;
    $uint normalBits = sign | ((expBits + 112u) << 23u) | (mant << 13u);
    $uint infBits = sign | 0x7F800000u | (mant << 13u);
    $float normalVal = as<float>(select(normalBits, infBits, expBits == 31u));
    $float subVal = cast<float>(mant) * (1.f / 16777216.f);
    return select(normalVal, select(subVal, -subVal, (h & 0x8000u) != 0u), expBits == 0u);
}

Float3 SampleSkyView(const ImageVar<float>& skyLut, const Float3& dir) {
    $float azimuth = atan2(dir.x, dir.z);
    $float u = azimuth * (1.f / (2.f * kPi)) + 0.5f;
    $float lat = asin(clamp(dir.y, -1.f, 1.f));
    $float signV = select(-1.f, 1.f, lat >= 0.f);
    $float v = 0.5f + signV * 0.5f * sqrt(abs(lat) / (kPi * 0.5f));
    v = clamp(v, 0.5f / 108.f, 1.f - 0.5f / 108.f);
    return skyLut.sample(make_float2(u, v), SamplerFilter::LINEAR_POINT, SamplerAddress::REPEAT).xyz();
}

Float3 SampleTransmittanceAtMu(const ImageVar<float>& transLut,
                               const Float& mu,
                               const Var<TitanLightingParams>& params) {
    $float rGround = params.PlanetRadiusKm;
    $float rAtmo = params.AtmosphereRadiusKm;
    $float r = rGround + clamp(params.CameraAltitudeKm, 0.01f, rAtmo - rGround - 0.01f);
    $float H = sqrt(luisa::compute::max(rAtmo * rAtmo - rGround * rGround, 1e-4f));
    $float rho = sqrt(luisa::compute::max(r * r - rGround * rGround, 0.f));
    $float disc = r * r * (mu * mu - 1.f) + rAtmo * rAtmo;
    $float d = luisa::compute::max(0.f, -r * mu + sqrt(luisa::compute::max(disc, 0.f)));
    $float dMin = rAtmo - r;
    $float dMax = rho + H;
    $float u = saturate((d - dMin) / luisa::compute::max(dMax - dMin, 1e-4f));
    $float v = saturate(rho / luisa::compute::max(H, 1e-4f));
    return transLut.sample(make_float2(u, v), SamplerFilter::LINEAR_POINT, SamplerAddress::EDGE).xyz();
}

Float3 Hash31(const UInt& seed) {
    $uint h = seed * 747796405u + 2891336453u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    $uint h2 = h * 1664525u + 1013904223u;
    $uint h3 = h2 * 22695477u + 1u;
    return make_float3(
        cast<float>(h & 1023u) / 1023.f,
        cast<float>(h2 & 1023u) / 1023.f,
        cast<float>(h3 & 1023u) / 1023.f);
}

// Physical solar disc (limb darkening), 3D spherical moon phase with earthshine, and blackbody stars.
Float3 EvaluateCelestials(const Float3& rd,
                          const Var<TitanLightingParams>& params,
                          const ImageVar<float>& transLut,
                          const Float3& skyRadiance) {
    $float3 out = make_float3(0.f);
    $float3 rawSun = make_float3(params.SunDir[0], params.SunDir[1], params.SunDir[2]);
    $float3 rawMoon = make_float3(params.MoonDir[0], params.MoonDir[1], params.MoonDir[2]);
    $bool sunActive = dot(rawSun, rawSun) > 0.25f;
    $bool moonActive = dot(rawMoon, rawMoon) > 0.25f;
    $float3 sunDir = normalize(rawSun + make_float3(0.f, 1e-6f, 0.f));
    $float3 moonDir = normalize(rawMoon + make_float3(0.f, -1e-6f, 0.f));
    $float weatherFade = saturate(1.f - params.RainLevel * 0.9f - params.ThunderLevel * 0.1f);

    // Limb-darkened sun disk (~1.8 deg visual diameter for pleasing Minecraft scale).
    $float cosSun = dot(rd, sunDir);
    constexpr float kSunCosRadius = 0.9994f;
    $if(sunActive & (cosSun > kSunCosRadius) & (rd.y > -0.02f)) {
        $float rNorm = sqrt(saturate((1.f - cosSun * cosSun) / (1.f - kSunCosRadius * kSunCosRadius)));
        $float muDisk = sqrt(luisa::compute::max(1.f - rNorm * rNorm, 0.f));
        $float limb = 0.4f + 0.6f * pow(muDisk, 0.6f);
        $float3 tSun = SampleTransmittanceAtMu(transLut, sunDir.y, params);
        out += tSun * (params.SunIntensity * 12.f * limb * weatherFade);
    };

    // 3D spherical moon lit by true sunDir + subtle earthshine.
    $float cosMoon = dot(rd, moonDir);
    constexpr float kMoonCosRadius = 0.9990f;
    $if(moonActive & (cosMoon > kMoonCosRadius) & (rd.y > -0.02f)) {
        $float3 refUp = select(make_float3(0.f, 1.f, 0.f), make_float3(1.f, 0.f, 0.f), abs(moonDir.y) > 0.9f);
        $float3 moonRight = normalize(cross(refUp, moonDir));
        $float3 moonUp = normalize(cross(moonDir, moonRight));
        $float sinMax = sqrt(1.f - kMoonCosRadius * kMoonCosRadius);
        $float px = dot(rd, moonRight) / sinMax;
        $float py = dot(rd, moonUp) / sinMax;
        $float r2 = px * px + py * py;
        $if(r2 < 1.f) {
            $float pz = sqrt(1.f - r2);
            $float3 moonN = normalize(moonRight * px + moonUp * py - moonDir * pz);
            $float lit = select(0.f, saturate(dot(moonN, sunDir)), sunActive);
            $float3 tMoon = SampleTransmittanceAtMu(transLut, moonDir.y, params);
            $float earthshine = 0.04f;
            out += tMoon * make_float3(0.75f, 0.82f, 0.96f) * (params.MoonIntensity * 8.f * (lit + earthshine) * weatherFade);
        };
    };

    // Blackbody starfield appearing organically as sky luminance drops during twilight/night.
    $float skyLum = dot(skyRadiance, make_float3(0.2126f, 0.7152f, 0.0722f));
    $float starVis = saturate((0.12f - skyLum) * 10.f) * saturate(rd.y * 5.f) * weatherFade;
    $if(starVis > 0.001f) {
        $float3 cellF = rd * 180.f;
        $int3 cell = make_int3(floor(cellF));
        $uint seed = (cast<uint32_t>(cell.x + 512) * 73856093u) ^
                     (cast<uint32_t>(cell.y + 512) * 19349663u) ^
                     (cast<uint32_t>(cell.z + 512) * 83492791u);
        $float3 rnd = Hash31(seed);
        $if(rnd.x > 0.985f) {
            $float3 jitter = fract(cellF) - (make_float3(0.25f) + rnd * 0.5f);
            $float distSq = dot(jitter, jitter);
            $float spark = exp(-distSq * 42.f) * (0.4f + 2.2f * rnd.y * rnd.y);
            // Map rnd.z across blackbody colors: blue-white O/B -> yellow G -> orange K/M.
            $float3 starCol = lerp(make_float3(0.72f, 0.82f, 1.0f), make_float3(1.0f, 0.80f, 0.62f), rnd.z);
            out += starCol * (spark * starVis * 0.9f);
        };
    };
    return out;
}

// Turquin (2019) multi-scattering GGX + Burley diffuse BRDF evaluation.
Float3 EvaluateDirectLight(const Float3& N,
                           const Float3& V,
                           const Float3& L,
                           const Float3& radiance,
                           const Float3& albedo,
                           const Float& roughness,
                           const Float& metallic,
                           const Float3& F0,
                           const Float& eMs,
                           const Float& subsurface,
                           bool allowSss) {
    $float noL = saturate(dot(N, L));
    $float noV = luisa::compute::max(saturate(dot(N, V)), 1e-4f);
    $float3 H = normalize(V + L + make_float3(0.f, 1e-6f, 0.f));
    $float noH = saturate(dot(N, H));
    $float voH = saturate(dot(V, H));

    $float alpha = roughness * roughness;
    $float a2 = alpha * alpha;
    $float denom = noH * noH * (a2 - 1.f) + 1.f;
    $float D = a2 / luisa::compute::max(kPi * denom * denom, 1e-6f);
    $float k = ((roughness + 1.f) * (roughness + 1.f)) * 0.125f;
    $float gV = noV / (noV * (1.f - k) + k);
    $float gL = noL / (noL * (1.f - k) + k);
    $float G = gV * gL;
    $float3 F = F0 + (make_float3(1.f) - F0) * pow(1.f - voH, 5.f);

    // Turquin energy compensation boosts rough specular lobes lost to single-scatter masking.
    $float3 fMs = make_float3(1.f) + F0 * ((1.f - eMs) / luisa::compute::max(eMs, 0.05f));
    $float3 spec = ((D * G) / luisa::compute::max(4.f * noV * noL, 1e-5f)) * F * fMs;

    // Burley diffuse lobe.
    $float fd90 = 0.5f + 2.f * voH * voH * roughness;
    $float lightScatter = 1.f + (fd90 - 1.f) * pow(1.f - noL, 5.f);
    $float viewScatter = 1.f + (fd90 - 1.f) * pow(1.f - noV, 5.f);
    $float3 diff = (albedo * (1.f - metallic) * (1.f / kPi)) * (lightScatter * viewScatter);

    $float3 res = (diff + spec) * (radiance * noL);
    if (allowSss) {
        // Dual-lobe backlit thin translucency for leaves, grass, and translucent flora.
        $float backLit = pow(saturate(dot(V, -L)), 4.f);
        $float wrap = saturate((dot(N, L) + 0.35f) / 1.35f) * 0.35f;
        $float3 sssTint = lerp(albedo, albedo * make_float3(1.15f, 1.35f, 0.72f), 0.5f);
        res += sssTint * radiance * (subsurface * (backLit * 0.85f + wrap));
    }
    return res;
}

bool CompileTitanDeferredLighting(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel2D kernel = [](const Var<TitanLightingParams>& params,
                         ImageVar<float> gbufferA,
                         ImageVar<uint32_t> gbufferB,
                         ImageVar<uint32_t> gbufferC,
                         ImageVar<float> mainDepth,
                         ImageVar<uint32_t> tileMaskTex,
                         ImageVar<float> preHdr0A,
                         ImageVar<float> transLut,
                         ImageVar<float> skyViewLut,
                         ImageVar<float> turquinLut,
                         VolumeVar<float> aerialVol,
                         ImageVar<float> directShadowMask,
                         ImageVar<float> cortaoTex,
                         ImageVar<float> hdrOut) {
        set_block_size(8u, 8u, 1u);
        auto loadMat4 = MakeLoadMat4Callable();
        $uint2 px = dispatch_id().xy();
        $if((px.x < params.ScreenWidth) & (px.y < params.ScreenHeight)) {
            $float2 uv = (make_float2(px) + 0.5f) / make_float2(cast<float>(params.ScreenWidth), cast<float>(params.ScreenHeight));
            $uint2 tileCoord = px >> 3u;
            $uint2 tileSz = tileMaskTex.size();
            $uint tileMask = tileMaskTex.read(make_uint2(luisa::compute::min(tileCoord.x, luisa::compute::max(tileSz.x, 1u) - 1u),
                                                         luisa::compute::min(tileCoord.y, luisa::compute::max(tileSz.y, 1u) - 1u)))
                                 .x;

            // Reconstruct camera-relative world ray direction (Vulkan Y-down clip space).
            $float ndcX = uv.x * 2.f - 1.f;
            $float ndcY = uv.y * 2.f - 1.f;
            $float depth = mainDepth.read(px).x;
            $float4x4 invProj = loadMat4(params.InvProj);
            $float4x4 invRot = loadMat4(params.InvViewRot);
            $float4 rayNearH = invProj * make_float4(ndcX, ndcY, 1.f, 1.f);
            $float4 rayFarH = invProj * make_float4(ndcX, ndcY, 0.05f, 1.f);
            $float nearW = select(rayNearH.w, select(-1e-6f, 1e-6f, rayNearH.w >= 0.f), abs(rayNearH.w) < 1e-6f);
            $float farW = select(rayFarH.w, select(-1e-6f, 1e-6f, rayFarH.w >= 0.f), abs(rayFarH.w) < 1e-6f);
            $float3 viewDir = normalize(rayFarH.xyz() / farW - rayNearH.xyz() / nearW);
            $float3 worldRd = normalize((invRot * make_float4(viewDir, 0.f)).xyz());

            $uint4 gc = gbufferC.read(px);
            $uint flags = (gc.y >> 4u) & 0xFu;
            $float3 result = make_float3(0.f);

            $if((flags & kTitanSurfaceValid) == 0u) {
                $if(depth <= 0.f) {
                    // Sky pixel: Hillaire Sky-View LUT + physical sun, 3D moon phase, blackbody stars.
                    $float3 sky = SampleSkyView(skyViewLut, worldRd);
                    $if((params.DimensionFlags & kDimOverworld) != 0u) {
                        sky += EvaluateCelestials(worldRd, params, transLut, sky);
                    };
                    // Attenuate sky through dense camera media (water/lava/powder snow) so submerged
                    // viewpoints never see clear blue skies or sun disks past render distance.
                    $if(params.CameraMedium != 0u) {
                        $float4 apFar = aerialVol.sample(make_float3(uv.x, uv.y, 31.5f / 32.f), SamplerFilter::LINEAR_POINT, SamplerAddress::EDGE);
                        sky = sky * apFar.w + apFar.xyz();
                    };
                    result = sky;
                }
                $else {
                    // BIT_PRELIT_0A: keep external/Sodium pre-lit radiance intact, apply 3D aerial perspective.
                    $float4 viewPos = invProj * make_float4(ndcX, ndcY, depth, 1.f);
                    $float distM = length(viewPos.xyz() / luisa::compute::max(abs(viewPos.w), 1e-6f));
                    $float zNorm = saturate(sqrt(saturate(distM / luisa::compute::max(params.AerialMaxDistM, 1.f))));
                    $float zUv = (zNorm * 31.f + 0.5f) / 32.f;
                    $float4 ap = aerialVol.sample(make_float3(uv.x, uv.y, zUv), SamplerFilter::LINEAR_POINT, SamplerAddress::EDGE);
                    $float3 preLit = luisa::compute::max(preHdr0A.read(px).xyz(), make_float3(0.f));
                    result = preLit * ap.w + ap.xyz();
                };
            }
            $else {
                $float4 ga = gbufferA.read(px);
                $uint4 gb = gbufferB.read(px);
                $float3 albedo = ga.xyz();
                $float microAo = ga.w;
                $float2 octN = make_float2((cast<float>(gb.x) / 65535.f) * 2.f - 1.f,
                                           (cast<float>(gb.y) / 65535.f) * 2.f - 1.f);
                $float3 N = UnpackOctNormal(octN);
                $float3 V = -worldRd;
                $float cortaoAo = 1.f;
                $float3 bentNormal = N;
                $bool hasValidCortao = false;
                $if((params.VsmFlags & kTitanLightingFlagHasCortao) != 0u) {
                    $uint2 aoSz = cortaoTex.size();
                    $float4 cortaoSample = cortaoTex.read(make_uint2(
                        luisa::compute::min(px.x, luisa::compute::max(aoSz.x, 1u) - 1u),
                        luisa::compute::min(px.y, luisa::compute::max(aoSz.y, 1u) - 1u)));
                    $if(cortaoSample.w > 0.01f) {
                        cortaoAo = cortaoSample.z;
                        bentNormal = UnpackOctNormal(cortaoSample.xy() * 2.f - 1.f);
                        hasValidCortao = true;
                    };
                };
                $float roughness = clamp(cast<float>(gb.w & 255u) / 255.f, 0.04f, 1.f);
                $float rmNorm = cast<float>((gb.w >> 8u) & 255u) / 255.f;
                $bool isMetal = ((flags & kTitanSurfaceMetallic) != 0u) & ((tileMask & kTitanTileMetallic) != 0u);
                $float metallic = select(0.f, rmNorm, isMetal);
                $float dielectricF0 = select(rmNorm * 0.25f, 0.04f, isMetal);
                $float3 F0 = lerp(make_float3(dielectricF0), albedo, metallic);
                $float subsurface = cast<float>((gc.y >> 8u) & 255u) / 255.f;
                $bool isFoliage = ((flags & (kTitanSurfaceSubsurface | kTitanSurfaceFoliage)) != 0u) &
                                  ((tileMask & kTitanTileFoliageSss) != 0u);

                $float blockLight = cast<float>(gc.z & 255u) / 255.f;
                $float skyLight = cast<float>((gc.z >> 8u) & 255u) / 255.f;
                $float emissive = select(0.f, HalfBitsToFloat(gc.w), (tileMask & kTitanTileEmissive) != 0u);

                $float noV = luisa::compute::max(saturate(dot(N, V)), 1e-4f);
                $float2 eLut = turquinLut.sample(make_float2(noV, roughness), SamplerFilter::LINEAR_POINT, SamplerAddress::EDGE).xy();
                $float eMs = luisa::compute::max(eLut.x, 0.05f);

                $float skyVis = pow(saturate(skyLight), 1.35f);
                $float weatherDim = 1.f - 0.65f * params.RainLevel - 0.25f * params.ThunderLevel;

                $uint2 shadowSz = directShadowMask.size();
                $float directShadow = directShadowMask.read(make_uint2(
                                                                luisa::compute::min(px.x, luisa::compute::max(shadowSz.x, 1u) - 1u),
                                                                luisa::compute::min(px.y, luisa::compute::max(shadowSz.y, 1u) - 1u)))
                                          .x;

                $float4 viewPos = invProj * make_float4(ndcX, ndcY, luisa::compute::max(depth, 1e-6f), 1.f);
                $float3 viewPos3 = viewPos.xyz() / luisa::compute::max(abs(viewPos.w), 1e-6f);
                $float distM = length(viewPos3);

                $uint vsmFlags = params.VsmFlags;
                $bool vsmActive = (vsmFlags & 8u) != 0u;
                $bool hasStatic360 = vsmActive & ((vsmFlags & 1u) != 0u);
                $bool trackingSun = vsmActive & ((vsmFlags & 2u) != 0u);
                $bool trackingMoon = vsmActive & ((vsmFlags & 4u) != 0u);

                $float caveT = saturate(skyLight / (2.f / 15.f));
                $float caveGate = caveT * caveT * (3.f - 2.f * caveT);
                $float fallbackShadow = luisa::compute::min(directShadow, skyVis);
                $float trackedShadow = fallbackShadow;
                $if(hasStatic360) {
                    $float3 vsmR = make_float3(params.VsmLightRight[0], params.VsmLightRight[1], params.VsmLightRight[2]);
                    $float3 vsmU = make_float3(params.VsmLightUp[0], params.VsmLightUp[1], params.VsmLightUp[2]);
                    $float3 vsmF = cross(vsmR, vsmU);
                    $float3 camRelPos = (invRot * make_float4(viewPos3, 0.f)).xyz();
                    // Measure fade continuously from the camera inside the guaranteed page/slab-safe extent
                    // (7 * outerPageSize - 2 * outerTexelSize; ZHalfExtent - 82 m) so page snaps never pop shadows.
                    $float safeOuterXY = luisa::compute::max(params.VsmOuterRadius * (447.f / 512.f), 1.f);
                    $float safeOuterZ = luisa::compute::max(params.VsmZHalfExtent - 82.f, 1.f);
                    $float outerDistXY = luisa::compute::max(abs(dot(camRelPos, vsmR)), abs(dot(camRelPos, vsmU))) / safeOuterXY;
                    $float outerDistZ = abs(dot(camRelPos, vsmF)) / safeOuterZ;
                    $float outerDist = luisa::compute::max(outerDistXY, outerDistZ);
                    $float cascadeFade = saturate((outerDist - 0.90f) * 10.f);
                    trackedShadow = lerp(directShadow * caveGate, fallbackShadow, cascadeFade);
                };
                $float3 direct = make_float3(0.f);
                $if((params.DimensionFlags & kDimOverworld) != 0u) {
                    $float3 rawSun = make_float3(params.SunDir[0], params.SunDir[1], params.SunDir[2]);
                    $float3 rawMoon = make_float3(params.MoonDir[0], params.MoonDir[1], params.MoonDir[2]);
                    $bool sunActive = dot(rawSun, rawSun) > 0.25f;
                    $bool moonActive = dot(rawMoon, rawMoon) > 0.25f;
                    $float3 sunDir = normalize(rawSun + make_float3(0.f, 1e-6f, 0.f));
                    $float3 moonDir = normalize(rawMoon + make_float3(0.f, -1e-6f, 0.f));
                    // Align direct-light horizon cutoff (-0.02) with VSM tracking handoff and smoothly
                    // blend tracked vs skyVis shadows across dawn/dusk while keeping sun/moon masks isolated.
                    $float sunTrackWeight = saturate((sunDir.y + 0.02f) * 25.f);
                    $float moonHandoff = select(1.f, saturate((-0.02f - sunDir.y) * 25.f), sunActive);
                    $float moonTrackWeight = moonHandoff * saturate((moonDir.y + 0.02f) * 25.f);
                    $float sunShadow = select(skyVis, lerp(skyVis, trackedShadow, sunTrackWeight), trackingSun);
                    $float moonShadow = select(skyVis, lerp(skyVis, trackedShadow, moonTrackWeight), trackingMoon);
                    $float cosThetaAo = sqrt(saturate(1.f - microAo));
                    $float microStrength = saturate((1.f - microAo) * 4.f);
                    $if(sunActive & (sunDir.y > -0.02f)) {
                        $float3 tSun = SampleTransmittanceAtMu(transLut, sunDir.y, params);
                        $float horizonFade = saturate((sunDir.y + 0.02f) * 10.f);
                        $float sunMicroVis = lerp(
                            1.f,
                            saturate((dot(N, sunDir) - cosThetaAo + 0.12f) * (1.f / 0.24f)),
                            microStrength);
                        $float3 sunRad = tSun * (params.SunIntensity * weatherDim * horizonFade * sunShadow * sunMicroVis);
                        direct += EvaluateDirectLight(N, V, sunDir, sunRad, albedo, roughness, metallic, F0, eMs, subsurface, false);
                        $if(isFoliage) {
                            $float backLit = pow(saturate(dot(V, -sunDir)), 4.f);
                            $float wrap = saturate((dot(N, sunDir) + 0.35f) / 1.35f) * 0.35f;
                            $float3 sssTint = lerp(albedo, albedo * make_float3(1.15f, 1.35f, 0.72f), 0.5f);
                            direct += sssTint * (sunRad * 0.65f) * (subsurface * (backLit * 0.85f + wrap));
                        };
                    };
                    $if(moonActive & (moonDir.y > -0.02f)) {
                        $float3 tMoon = SampleTransmittanceAtMu(transLut, moonDir.y, params);
                        $float horizonFade = saturate((moonDir.y + 0.02f) * 10.f);
                        $float moonMicroVis = lerp(
                            1.f,
                            saturate((dot(N, moonDir) - cosThetaAo + 0.12f) * (1.f / 0.24f)),
                            microStrength);
                        $float3 moonRad = tMoon * make_float3(0.55f, 0.68f, 0.95f) *
                                          (params.MoonIntensity * (1.f - 0.5f * params.RainLevel) * horizonFade * moonShadow * moonMicroVis);
                        direct += EvaluateDirectLight(N, V, moonDir, moonRad, albedo, roughness, metallic, F0, eMs, subsurface, false);
                    };
                };

                // Ambient hemisphere irradiance steered by 3D world-space BentNormal.
                $float3 zenithSky = SampleSkyView(skyViewLut, make_float3(0.f, 1.f, 0.f));
                $float3 horizSky = SampleSkyView(skyViewLut, normalize(make_float3(bentNormal.x, luisa::compute::max(bentNormal.y, 0.08f), bentNormal.z)));
                $float bentUp = saturate(bentNormal.y * 0.5f + 0.5f);
                $float3 reflDir = reflect(-V, N);
                $float3 reflSky = SampleSkyView(skyViewLut, reflDir);
                $float3 ambientIrr = lerp(horizSky, zenithSky * 0.65f + horizSky * 0.35f, bentUp) * (skyVis * 0.85f + 0.06f);
                $if((params.DimensionFlags & kDimNether) != 0u) {
                    ambientIrr = make_float3(0.28f, 0.12f, 0.07f);
                    reflSky = ambientIrr * 0.6f;
                }
                $elif((params.DimensionFlags & kDimEnd) != 0u) {
                    ambientIrr = make_float3(0.14f, 0.11f, 0.22f);
                    reflSky = ambientIrr * 0.6f;
                };

                // Jimenez multi-bounce albedo AO + physical cone-cone intersection GTSO.
                $float aoV = saturate(cortaoAo * microAo);
                $float3 mbA = 2.0404f * albedo - make_float3(0.3324f);
                $float3 mbB = -4.7951f * albedo + make_float3(0.6417f);
                $float3 mbC = 2.7552f * albedo + make_float3(0.6903f);
                $float3 aoMultiBounce = saturate(luisa::compute::max(make_float3(aoV), ((mbA * aoV + mbB) * aoV + mbC) * aoV));

                auto evalConeOverlap = [](const Float& aR, const Float& aV, const Float& b) {
                    $float minDiff = abs(aR - aV);
                    $float maxSum = aR + aV;
                    $float fullCap = 1.f - luisa::compute::max(cos(aR), cos(aV));
                    $float reflCap = luisa::compute::max(1.f - cos(aR), 1e-4f);
                    $float tOverlap = saturate((b - minDiff) / luisa::compute::max(maxSum - minDiff, 1e-4f));
                    $float smoothOverlap = 1.f - tOverlap * tOverlap * (3.f - 2.f * tOverlap);
                    return select(saturate((fullCap / reflCap) * smoothOverlap), 0.f, b >= maxSum);
                };
                $float gtso = 1.f;
                $if(hasValidCortao & (cortaoAo < 1.f)) {
                    $float alphaR = clamp(roughness * (0.25f + 0.75f * roughness) * (0.5f * kPi), 0.03f, 0.5f * kPi);
                    $float alphaV = acos(clamp(1.f - cortaoAo, 0.f, 1.f));
                    $float beta = acos(clamp(dot(reflDir, bentNormal), -1.f, 1.f));
                    $float betaHemi = acos(clamp(dot(reflDir, N), -1.f, 1.f));
                    $float rawCone = evalConeOverlap(alphaR, alphaV, beta);
                    $float hemiCone = luisa::compute::max(evalConeOverlap(alphaR, 0.5f * kPi, betaHemi), 1e-2f);
                    $float fadeT = saturate((1.f - cortaoAo) * (1.f / 0.06f));
                    $float occFade = fadeT * fadeT * (3.f - 2.f * fadeT);
                    gtso = lerp(1.f, saturate(rawCone / hemiCone), occFade);
                };
                $float microSpecAo = saturate(pow(noV + microAo, exp2(-16.f * roughness - 1.f)) - 1.f + microAo);
                $float specAo = gtso * microSpecAo;

                $float3 envBrdf = F0 * eLut.y + make_float3(eLut.x - eLut.y);
                $float3 kD = saturate(make_float3(1.f) - envBrdf) * (1.f - metallic);
                $float3 ambientDiff = kD * albedo * ambientIrr * aoMultiBounce;
                $float3 envSpec = lerp(ambientIrr * 0.55f, reflSky, saturate(1.f - roughness * 0.85f));
                $float3 ambientSpec = envSpec * envBrdf * specAo * (skyVis * 0.9f + 0.1f);

                // Nonlinear ~2200 K torch/lantern BlockLight + HDR emissive materials.
                $float3 blockRad = make_float3(1.0f, 0.56f, 0.24f) * (pow(blockLight, 2.2f) * 2.8f);
                $float3 blockLit = albedo * (1.f - metallic * 0.8f) * blockRad * (0.4f + 0.6f * aoV);
                $float3 emissiveCol = albedo * (emissive * 2.5f);

                $float3 lit = direct + ambientDiff + ambientSpec + blockLit + emissiveCol;

                // Apply Hillaire 32^3 Aerial Perspective volume using reconstructed camera distance.
                $float zNorm = saturate(sqrt(saturate(distM / luisa::compute::max(params.AerialMaxDistM, 1.f))));
                $float zUv = (zNorm * 31.f + 0.5f) / 32.f;
                $float4 ap = aerialVol.sample(make_float3(uv.x, uv.y, zUv), SamplerFilter::LINEAR_POINT, SamplerAddress::EDGE);
                result = lit * ap.w + ap.xyz();
            };

            hdrOut.write(px, make_float4(luisa::compute::max(result.x, 0.f),
                                         luisa::compute::max(result.y, 0.f),
                                         luisa::compute::max(result.z, 0.f), 1.f));
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanDeferredLightingSignature>(target, kernel, out, error);
}

}  // namespace

compiler::LuisaComputeShaderDesc<TitanDeferredLightingSignature> TitanDeferredLightingShaderDesc() noexcept {
    return {"luciora:titan/deferred_lighting", &CompileTitanDeferredLighting};
}

}  // namespace luciora::shaders
