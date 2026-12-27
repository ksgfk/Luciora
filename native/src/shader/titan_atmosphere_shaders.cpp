#include "shader/titan_atmosphere_shaders.h"

#include "builtin_shader_common.h"
#include "compiler/luisa_dsl_compile.h"

#include <cmath>
#include <numbers>

LUISA_STRUCT(luciora::shaders::TitanAtmosphereParams,
             SunDir, SunIntensity, MoonDir, MoonIntensity,
             PlanetRadiusKm, AtmosphereRadiusKm, CameraAltitudeKm, Turbidity,
             RainLevel, ThunderLevel, DimensionFlags, CameraMedium){};
LUISA_STRUCT(luciora::shaders::TitanAerialParams,
             InvProj, InvViewRot, Atmo, MaxDistKm, VolumeSize, Pad){};

namespace luciora::shaders {
namespace {

using namespace luisa::compute;  // NOLINT(google-build-using-namespace)

constexpr float kPi = std::numbers::pi_v<float>;
constexpr float kRayleighScaleHeight = 8.0f;
constexpr float kMieScaleHeight = 1.2f;
constexpr float kOzoneCenterKm = 25.0f;
constexpr float kOzoneHalfWidthKm = 15.0f;
constexpr uint32_t kDimOverworld = 1u << 1u;
constexpr uint32_t kDimNether = 1u << 2u;
constexpr uint32_t kDimEnd = 1u << 3u;
constexpr uint32_t kDimHasSkylight = 1u << 0u;
constexpr uint32_t kMediumWater = 1u;
constexpr uint32_t kMediumLava = 2u;
constexpr uint32_t kMediumPowderSnow = 3u;

Float2 RaySphereIntersect(const Float3& ro, const Float3& rd, const Float& radius) {
    $float b = dot(ro, rd);
    $float c = dot(ro, ro) - radius * radius;
    $float disc = b * b - c;
    $float sqrtDisc = sqrt(luisa::compute::max(disc, 0.f));
    return select(make_float2(-1.f, -1.f), make_float2(-b - sqrtDisc, -b + sqrtDisc), disc >= 0.f);
}

Float RayleighPhase(const Float& cosTheta) {
    return (3.f / (16.f * kPi)) * (1.f + cosTheta * cosTheta);
}

Float MiePhaseCornetteShanks(const Float& cosTheta, const Float& g) {
    $float g2 = g * g;
    $float num = 3.f * (1.f - g2) * (1.f + cosTheta * cosTheta);
    $float den = (8.f * kPi) * (2.f + g2) * pow(luisa::compute::max(1.f + g2 - 2.f * g * cosTheta, 1e-4f), 1.5f);
    return num / den;
}

void SampleMedium(const Float& altitudeKm,
                  const Var<TitanAtmosphereParams>& params,
                  Float3& rayleighScat,
                  Float3& mieScat,
                  Float3& extinction) {
    $float h = luisa::compute::max(altitudeKm, 0.f);
    $float rDensity = exp(-h / kRayleighScaleHeight);
    $float mDensity = exp(-h / kMieScaleHeight);
    // Ozone Chappuis absorption tent profile produces natural amber/violet twilights instead of green skies.
    $float oDensity = luisa::compute::max(0.f, 1.f - abs(h - kOzoneCenterKm) / kOzoneHalfWidthKm);
    $float aerosolScale = luisa::compute::max(0.1f, params.Turbidity * (1.f + params.RainLevel * 3.5f + params.ThunderLevel * 2.0f));
    rayleighScat = make_float3(5.802e-3f, 13.558e-3f, 33.100e-3f) * rDensity;
    mieScat = make_float3(3.996e-3f) * (mDensity * aerosolScale);
    $float3 mieAbs = make_float3(4.400e-3f) * (mDensity * aerosolScale);
    $float3 ozoneAbs = make_float3(0.650e-3f, 1.881e-3f, 0.085e-3f) * oDensity;
    extinction = rayleighScat + mieScat + mieAbs + ozoneAbs;
}

Float2 TransmittanceUvFromAltitudeMu(const Float& r, const Float& mu, const Float& rGround, const Float& rAtmo) {
    $float H = sqrt(luisa::compute::max(rAtmo * rAtmo - rGround * rGround, 1e-4f));
    $float rho = sqrt(luisa::compute::max(r * r - rGround * rGround, 0.f));
    $float disc = r * r * (mu * mu - 1.f) + rAtmo * rAtmo;
    $float d = luisa::compute::max(0.f, -r * mu + sqrt(luisa::compute::max(disc, 0.f)));
    $float dMin = rAtmo - r;
    $float dMax = rho + H;
    $float u = saturate((d - dMin) / luisa::compute::max(dMax - dMin, 1e-4f));
    $float v = saturate(rho / luisa::compute::max(H, 1e-4f));
    return make_float2(u, v);
}

Float3 SampleTransmittance(const ImageVar<float>& transLut,
                           const Float& r,
                           const Float& mu,
                           const Float& rGround,
                           const Float& rAtmo) {
    $float2 uv = TransmittanceUvFromAltitudeMu(r, mu, rGround, rAtmo);
    return transLut.sample(uv, SamplerFilter::LINEAR_POINT, SamplerAddress::EDGE).xyz();
}

Float3 IntegrateAtmosphereSegment(const Float3& ro,
                                  const Float3& rd,
                                  const Float& rayLength,
                                  const Var<TitanAtmosphereParams>& params,
                                  const ImageVar<float>& transLut,
                                  const ImageVar<float>& multiScatLut,
                                  uint32_t steps,
                                  Float3& outTransmittance) {
    $float rGround = params.PlanetRadiusKm;
    $float rAtmo = params.AtmosphereRadiusKm;
    $float3 sunDir = normalize(make_float3(params.SunDir[0], params.SunDir[1], params.SunDir[2]) + make_float3(0.f, 1e-6f, 0.f));
    $float3 moonDir = normalize(make_float3(params.MoonDir[0], params.MoonDir[1], params.MoonDir[2]) + make_float3(0.f, -1e-6f, 0.f));
    $float sunActive = select(0.f, 1.f, dot(make_float3(params.SunDir[0], params.SunDir[1], params.SunDir[2]),
                                             make_float3(params.SunDir[0], params.SunDir[1], params.SunDir[2])) > 0.25f);
    $float moonActive = select(0.f, 1.f, dot(make_float3(params.MoonDir[0], params.MoonDir[1], params.MoonDir[2]),
                                              make_float3(params.MoonDir[0], params.MoonDir[1], params.MoonDir[2])) > 0.25f);
    $float cosSun = dot(rd, sunDir);
    $float cosMoon = dot(rd, moonDir);
    $float pRSun = RayleighPhase(cosSun);
    $float pMSun = MiePhaseCornetteShanks(cosSun, 0.80f);
    $float pRMoon = RayleighPhase(cosMoon);
    $float pMMoon = MiePhaseCornetteShanks(cosMoon, 0.76f);

    $float3 L = make_float3(0.f);
    $float3 throughput = make_float3(1.f);
    $float dt = rayLength / static_cast<float>(steps);
    $float weatherDim = 1.f - 0.65f * params.RainLevel - 0.25f * params.ThunderLevel;
    $float3 sunColor = make_float3(1.0f, 0.96f, 0.92f) * (params.SunIntensity * sunActive * weatherDim);
    $float3 moonColor = make_float3(0.45f, 0.58f, 0.85f) * (params.MoonIntensity * moonActive * (1.f - 0.5f * params.RainLevel));

    for (const auto& i : dynamic_range(steps)) {
        $float t = (cast<float>(i) + 0.5f) * dt;
        $float3 pos = ro + rd * t;
        $float r = length(pos);
        $float alt = luisa::compute::max(r - rGround, 0.f);
        $float3 up = pos / luisa::compute::max(r, 1e-4f);

        $float3 rayScat, mieScat, ext;
        SampleMedium(alt, params, rayScat, mieScat, ext);
        $float3 stepTrans = exp(-ext * dt);

        $float muSun = dot(up, sunDir);
        $float2 groundSun = RaySphereIntersect(pos, sunDir, rGround);
        $float sunVis = select(1.f, 0.f, (groundSun.x > 0.f) & (groundSun.y > 0.f));
        $float3 tSun = SampleTransmittance(transLut, r, muSun, rGround, rAtmo) * sunVis;

        $float muMoon = dot(up, moonDir);
        $float2 groundMoon = RaySphereIntersect(pos, moonDir, rGround);
        $float moonVis = select(1.f, 0.f, (groundMoon.x > 0.f) & (groundMoon.y > 0.f));
        $float3 tMoon = SampleTransmittance(transLut, r, muMoon, rGround, rAtmo) * moonVis;

        $float2 msUvSun = make_float2(saturate(muSun * 0.5f + 0.5f), saturate(alt / luisa::compute::max(rAtmo - rGround, 1e-4f)));
        $float3 msSun = multiScatLut.sample(msUvSun, SamplerFilter::LINEAR_POINT, SamplerAddress::EDGE).xyz();
        $float2 msUvMoon = make_float2(saturate(muMoon * 0.5f + 0.5f), msUvSun.y);
        $float3 msMoon = multiScatLut.sample(msUvMoon, SamplerFilter::LINEAR_POINT, SamplerAddress::EDGE).xyz();

        $float3 totalScat = rayScat + mieScat;
        $float3 sSun = (rayScat * pRSun + mieScat * pMSun) * tSun + totalScat * msSun;
        $float3 sMoon = (rayScat * pRMoon + mieScat * pMMoon) * tMoon + totalScat * msMoon;
        $float3 S = sSun * sunColor + sMoon * moonColor;

        $float3 sInt = (S - S * stepTrans) / luisa::compute::max(ext, make_float3(1e-6f));
        L += throughput * sInt;
        throughput *= stepTrans;
    }
    outTransmittance = throughput;
    return L;
}

bool CompileTurquinMultiScatterLut(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel2D kernel = [](ImageVar<float> lut) {
        set_block_size(8u, 8u, 1u);
        $uint2 tid = dispatch_id().xy();
        $uint2 sz = dispatch_size().xy();
        $if((tid.x < sz.x) & (tid.y < sz.y)) {
            $float noV = luisa::compute::max((cast<float>(tid.x) + 0.5f) / cast<float>(sz.x), 0.001f);
            $float rough = luisa::compute::max((cast<float>(tid.y) + 0.5f) / cast<float>(sz.y), 0.02f);
            $float alpha = rough * rough;
            $float a2 = alpha * alpha;
            $float k = ((rough + 1.f) * (rough + 1.f)) * 0.125f;

            // Integrate GGX directional albedo E(mu, r) using low-discrepancy Hammersley-like sampling.
            $float3 V = make_float3(sqrt(luisa::compute::max(0.f, 1.f - noV * noV)), 0.f, noV);
            $float sumE = 0.f;
            $float sumF = 0.f;
            constexpr uint32_t kSamples = 64u;
            for (const auto& i : dynamic_range(kSamples)) {
                $float u1 = (cast<float>(i) + 0.5f) / static_cast<float>(kSamples);
                // Van der Corput radical inverse base 2.
                $uint bits = i;
                bits = (bits << 16u) | (bits >> 16u);
                bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
                bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
                bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
                bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
                $float u2 = cast<float>(bits) * 2.3283064365386963e-10f;

                $float phi = 2.f * kPi * u1;
                $float cosTheta = sqrt((1.f - u2) / (1.f + (a2 - 1.f) * u2));
                $float sinTheta = sqrt(luisa::compute::max(0.f, 1.f - cosTheta * cosTheta));
                $float3 H = make_float3(cos(phi) * sinTheta, sin(phi) * sinTheta, cosTheta);
                $float3 L = 2.f * dot(V, H) * H - V;
                $float noL = luisa::compute::max(L.z, 0.f);
                $float noH = luisa::compute::max(H.z, 1e-4f);
                $float voH = luisa::compute::max(dot(V, H), 0.f);
                $if(noL > 0.f) {
                    $float gV = noV / (noV * (1.f - k) + k);
                    $float gL = noL / (noL * (1.f - k) + k);
                    $float G = gV * gL;
                    $float gVis = (G * voH) / luisa::compute::max(noH * noV, 1e-4f);
                    $float fc = pow(1.f - voH, 5.f);
                    sumE += gVis;
                    sumF += (1.f - fc) * gVis;
                };
            }
            $float E = saturate(sumE / static_cast<float>(kSamples));
            $float A = saturate(sumF / static_cast<float>(kSamples));
            lut.write(tid, make_float4(E, A, 0.f, 1.f));
        };
    };
    return compiler::CompileLuisaComputeKernel<TurquinLutSignature>(target, kernel, out, error);
}

bool CompileAtmosphereTransmittance(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel2D kernel = [](const Var<TitanAtmosphereParams>& params, ImageVar<float> lut) {
        set_block_size(8u, 8u, 1u);
        $uint2 tid = dispatch_id().xy();
        $uint2 sz = dispatch_size().xy();
        $if((tid.x < sz.x) & (tid.y < sz.y)) {
            $float2 uv = (make_float2(tid) + 0.5f) / make_float2(sz);
            $float rGround = params.PlanetRadiusKm;
            $float rAtmo = params.AtmosphereRadiusKm;
            $float H = sqrt(luisa::compute::max(rAtmo * rAtmo - rGround * rGround, 1e-4f));
            $float rho = H * uv.y;
            $float r = sqrt(rho * rho + rGround * rGround);
            $float dMin = rAtmo - r;
            $float dMax = rho + H;
            $float d = dMin + uv.x * (dMax - dMin);
            $float mu = select(1.f, (H * H - rho * rho - d * d) / luisa::compute::max(2.f * r * d, 1e-4f), d > 1e-5f);
            mu = clamp(mu, -1.f, 1.f);
            $float3 ro = make_float3(0.f, r, 0.f);
            $float3 rd = make_float3(sqrt(luisa::compute::max(0.f, 1.f - mu * mu)), mu, 0.f);
            $float2 hit = RaySphereIntersect(ro, rd, rAtmo);
            $float rayLen = luisa::compute::max(hit.y, 0.f);
            $float3 opticalDepth = make_float3(0.f);
            constexpr uint32_t kSteps = 40u;
            $float dt = rayLen / static_cast<float>(kSteps);
            for (const auto& i : dynamic_range(kSteps)) {
                $float3 p = ro + rd * ((cast<float>(i) + 0.5f) * dt);
                $float alt = luisa::compute::max(length(p) - rGround, 0.f);
                $float3 rs, ms, ext;
                SampleMedium(alt, params, rs, ms, ext);
                opticalDepth += ext * dt;
            }
            $float3 trans = exp(-opticalDepth);
            lut.write(tid, make_float4(trans.x, trans.y, trans.z, 1.f));
        };
    };
    return compiler::CompileLuisaComputeKernel<AtmosphereTransmittanceSignature>(target, kernel, out, error);
}

bool CompileAtmosphereMultiScatter(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel2D kernel = [](const Var<TitanAtmosphereParams>& params, ImageVar<float> transLut, ImageVar<float> msLut) {
        set_block_size(8u, 8u, 1u);
        $uint2 tid = dispatch_id().xy();
        $uint2 sz = dispatch_size().xy();
        $if((tid.x < sz.x) & (tid.y < sz.y)) {
            $float2 uv = (make_float2(tid) + 0.5f) / make_float2(sz);
            $float rGround = params.PlanetRadiusKm;
            $float rAtmo = params.AtmosphereRadiusKm;
            $float muSun = uv.x * 2.f - 1.f;
            $float alt = uv.y * (rAtmo - rGround);
            $float r = rGround + clamp(alt, 0.01f, rAtmo - rGround - 0.01f);
            $float3 ro = make_float3(0.f, r, 0.f);
            $float3 sunDir = normalize(make_float3(sqrt(luisa::compute::max(0.f, 1.f - muSun * muSun)), muSun, 0.f));

            $float3 l2 = make_float3(0.f);
            $float3 fMs = make_float3(0.f);
            constexpr uint32_t kDirs = 32u;
            constexpr uint32_t kSteps = 16u;
            constexpr float kIsoPhase = 1.f / (4.f * kPi);
            constexpr float kGoldenAngle = 2.39996323f;

            for (const auto& dIdx : dynamic_range(kDirs)) {
                $float y = 1.f - (2.f * (cast<float>(dIdx) + 0.5f)) / static_cast<float>(kDirs);
                $float rad = sqrt(luisa::compute::max(0.f, 1.f - y * y));
                $float phi = cast<float>(dIdx) * kGoldenAngle;
                $float3 rd = make_float3(cos(phi) * rad, y, sin(phi) * rad);
                $float2 hitGround = RaySphereIntersect(ro, rd, rGround);
                $float2 hitAtmo = RaySphereIntersect(ro, rd, rAtmo);
                $float rayLen = select(hitAtmo.y, hitGround.x, (hitGround.x > 0.f) & (hitGround.x < hitAtmo.y));
                $float dt = luisa::compute::max(rayLen, 0.f) / static_cast<float>(kSteps);

                $float3 throughput = make_float3(1.f);
                $float3 lumSum = make_float3(0.f);
                $float3 fSum = make_float3(0.f);
                for (const auto& s : dynamic_range(kSteps)) {
                    $float3 p = ro + rd * ((cast<float>(s) + 0.5f) * dt);
                    $float rp = length(p);
                    $float altP = luisa::compute::max(rp - rGround, 0.f);
                    $float3 up = p / luisa::compute::max(rp, 1e-4f);
                    $float3 rs, ms, ext;
                    SampleMedium(altP, params, rs, ms, ext);
                    $float3 scat = rs + ms;
                    $float3 stepTrans = exp(-ext * dt);

                    $float2 gSun = RaySphereIntersect(p, sunDir, rGround);
                    $float vis = select(1.f, 0.f, (gSun.x > 0.f) & (gSun.y > 0.f));
                    $float3 tSun = SampleTransmittance(transLut, rp, dot(up, sunDir), rGround, rAtmo) * vis;
                    $float3 sInt = (scat - scat * stepTrans) / luisa::compute::max(ext, make_float3(1e-6f));
                    lumSum += throughput * sInt * (tSun * kIsoPhase);
                    fSum += throughput * sInt;
                    throughput *= stepTrans;
                }
                // Simple ground albedo bounce (0.28 neutral terrain reflectance).
                $if((hitGround.x > 0.f) & (hitGround.x < hitAtmo.y)) {
                    $float3 gp = ro + rd * hitGround.x;
                    $float3 gn = normalize(gp);
                    $float nDotL = saturate(dot(gn, sunDir));
                    $float3 tGround = SampleTransmittance(transLut, rGround, dot(gn, sunDir), rGround, rAtmo);
                    lumSum += throughput * tGround * (0.28f / kPi) * nDotL;
                };
                l2 += lumSum;
                fMs += fSum;
            }
            $float invDirs = 1.f / static_cast<float>(kDirs);
            l2 *= invDirs;
            fMs *= invDirs;
            $float3 psi = l2 / luisa::compute::max(make_float3(1.f) - fMs, make_float3(0.05f));
            msLut.write(tid, make_float4(psi.x, psi.y, psi.z, 1.f));
        };
    };
    return compiler::CompileLuisaComputeKernel<AtmosphereMultiScatterSignature>(target, kernel, out, error);
}

bool CompileAtmosphereSkyView(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel2D kernel = [](const Var<TitanAtmosphereParams>& params,
                         ImageVar<float> transLut,
                         ImageVar<float> msLut,
                         ImageVar<float> skyView) {
        set_block_size(8u, 8u, 1u);
        $uint2 tid = dispatch_id().xy();
        $uint2 sz = dispatch_size().xy();
        $if((tid.x < sz.x) & (tid.y < sz.y)) {
            $float2 uv = (make_float2(tid) + 0.5f) / make_float2(sz);
            $float azimuth = (uv.x - 0.5f) * (2.f * kPi);
            // Non-linear horizon concentration matching Hillaire EGSR 2020.
            $float vCentered = uv.y - 0.5f;
            $float signV = select(-1.f, 1.f, vCentered >= 0.f);
            $float lat = signV * (kPi * 0.5f) * pow(luisa::compute::min(abs(vCentered) * 2.f, 1.f), 2.f);
            $float cosLat = cos(lat);
            $float3 rd = make_float3(cosLat * sin(azimuth), sin(lat), cosLat * cos(azimuth));

            $float3 sky = make_float3(0.f);
            $if((params.DimensionFlags & kDimNether) != 0u) {
                // Volcanic blackbody thermal glow for Nether.
                $float elev = saturate(rd.y * 0.5f + 0.5f);
                $float3 bottom = make_float3(0.32f, 0.08f, 0.03f);
                $float3 horizon = make_float3(0.55f, 0.14f, 0.05f);
                $float3 top = make_float3(0.08f, 0.02f, 0.015f);
                sky = select(lerp(bottom, horizon, elev * 2.f), lerp(horizon, top, (elev - 0.5f) * 2.f), elev > 0.5f);
            }
            $elif((params.DimensionFlags & kDimEnd) != 0u) {
                // Deep cosmic violet-indigo scattering for the End.
                $float elev = abs(rd.y);
                sky = lerp(make_float3(0.06f, 0.03f, 0.09f), make_float3(0.015f, 0.01f, 0.03f), elev);
            }
            $else {
                $float rGround = params.PlanetRadiusKm;
                $float rAtmo = params.AtmosphereRadiusKm;
                $float r = rGround + clamp(params.CameraAltitudeKm, 0.01f, rAtmo - rGround - 0.01f);
                $float3 ro = make_float3(0.f, r, 0.f);
                $float2 hitGround = RaySphereIntersect(ro, rd, rGround);
                $float2 hitAtmo = RaySphereIntersect(ro, rd, rAtmo);
                $bool hitsGround = (hitGround.x > 0.f) & (hitGround.x < hitAtmo.y);
                $float rayLen = select(hitAtmo.y, hitGround.x, hitsGround);
                $float3 trans = make_float3(1.f);
                sky = IntegrateAtmosphereSegment(ro, rd, luisa::compute::max(rayLen, 0.f), params, transLut, msLut, 24u, trans);
                $if(hitsGround) {
                    // Lambertian planet bounce prevents pitch-black voids below the horizon and in downward IBL reflections.
                    $float3 gp = ro + rd * hitGround.x;
                    $float3 gn = normalize(gp);
                    $float3 sunDir = normalize(make_float3(params.SunDir[0], params.SunDir[1], params.SunDir[2]) + make_float3(0.f, 1e-6f, 0.f));
                    $float3 moonDir = normalize(make_float3(params.MoonDir[0], params.MoonDir[1], params.MoonDir[2]) + make_float3(0.f, -1e-6f, 0.f));
                    $float weatherDim = 1.f - 0.65f * params.RainLevel - 0.25f * params.ThunderLevel;
                    $float nSun = saturate(dot(gn, sunDir));
                    $float nMoon = saturate(dot(gn, moonDir));
                    $float3 tSunG = SampleTransmittance(transLut, rGround, dot(gn, sunDir), rGround, rAtmo);
                    $float3 tMoonG = SampleTransmittance(transLut, rGround, dot(gn, moonDir), rGround, rAtmo);
                    $float3 planetAlbedo = make_float3(0.16f, 0.20f, 0.26f) * (1.f / kPi);
                    $float3 groundLum = planetAlbedo * (tSunG * (params.SunIntensity * weatherDim * nSun) +
                                                        tMoonG * make_float3(0.45f, 0.58f, 0.85f) * (params.MoonIntensity * nMoon));
                    sky += trans * groundLum;
                };
                // Night sky subtle airglow floor so pitch-black nights still read clearly.
                $float airglow = select(0.002f, 0.006f, (params.DimensionFlags & kDimHasSkylight) != 0u);
                sky += make_float3(0.004f, 0.007f, 0.016f) * (airglow * 100.f) * saturate(0.4f + rd.y * 0.6f);
            };
            skyView.write(tid, make_float4(sky.x, sky.y, sky.z, 1.f));
        };
    };
    return compiler::CompileLuisaComputeKernel<AtmosphereSkyViewSignature>(target, kernel, out, error);
}

bool CompileAtmosphereAerialPerspective(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel3D kernel = [](const Var<TitanAerialParams>& params,
                         ImageVar<float> transLut,
                         ImageVar<float> msLut,
                         VolumeVar<float> aerialVol) {
        set_block_size(4u, 4u, 4u);
        $uint3 tid = dispatch_id();
        $uint3 sz = dispatch_size();
        $if((tid.x < sz.x) & (tid.y < sz.y) & (tid.z < sz.z)) {
            $float2 uv = (make_float2(tid.xy()) + 0.5f) / make_float2(sz.xy());
            $float ndcX = uv.x * 2.f - 1.f;
            $float ndcY = uv.y * 2.f - 1.f;
            $float4x4 invProj = MakeLoadMat4Callable()(params.InvProj);
            $float4x4 invRot = MakeLoadMat4Callable()(params.InvViewRot);
            $float4 viewPos = invProj * make_float4(ndcX, ndcY, 0.5f, 1.f);
            $float3 viewDir = normalize(viewPos.xyz() / luisa::compute::max(abs(viewPos.w), 1e-6f));
            $float3 rd = normalize((invRot * make_float4(viewDir, 0.f)).xyz());

            $float slice = cast<float>(tid.z) / luisa::compute::max(cast<float>(sz.z - 1u), 1.f);
            $float distKm = slice * slice * params.MaxDistKm;

            $float3 inScatter = make_float3(0.f);
            $float meanTrans = 1.f;

            $if(params.Atmo.CameraMedium == kMediumWater) {
                $float distM = distKm * 1000.f;
                $float3 ext = make_float3(0.14f, 0.045f, 0.025f);
                $float3 T = exp(-ext * distM);
                inScatter = make_float3(0.02f, 0.09f, 0.16f) * (make_float3(1.f) - T);
                meanTrans = dot(T, make_float3(0.3333f));
            }
            $elif(params.Atmo.CameraMedium == kMediumLava) {
                $float distM = distKm * 1000.f;
                $float3 T = exp(-make_float3(1.2f, 2.0f, 3.0f) * distM);
                inScatter = make_float3(2.2f, 0.35f, 0.04f) * (make_float3(1.f) - T);
                meanTrans = dot(T, make_float3(0.3333f));
            }
            $elif(params.Atmo.CameraMedium == kMediumPowderSnow) {
                $float distM = distKm * 1000.f;
                $float3 T = exp(-make_float3(0.85f) * distM);
                inScatter = make_float3(0.55f, 0.65f, 0.78f) * (make_float3(1.f) - T);
                meanTrans = dot(T, make_float3(0.3333f));
            }
            $elif((params.Atmo.DimensionFlags & kDimNether) != 0u) {
                $float distM = distKm * 1000.f;
                $float3 ext = make_float3(0.012f, 0.018f, 0.022f);
                $float3 T = exp(-ext * distM);
                inScatter = make_float3(0.28f, 0.07f, 0.03f) * (make_float3(1.f) - T);
                meanTrans = dot(T, make_float3(0.3333f));
            }
            $elif((params.Atmo.DimensionFlags & kDimEnd) != 0u) {
                $float distM = distKm * 1000.f;
                $float3 ext = make_float3(0.0045f, 0.0055f, 0.0040f);
                $float3 T = exp(-ext * distM);
                inScatter = make_float3(0.045f, 0.022f, 0.068f) * (make_float3(1.f) - T);
                meanTrans = dot(T, make_float3(0.3333f));
            }
            $elif((params.Atmo.DimensionFlags & kDimOverworld) != 0u) {
                $float rGround = params.Atmo.PlanetRadiusKm;
                $float r = rGround + clamp(params.Atmo.CameraAltitudeKm, 0.01f, params.Atmo.AtmosphereRadiusKm - rGround - 0.01f);
                $float3 ro = make_float3(0.f, r, 0.f);
                $float3 T = make_float3(1.f);
                inScatter = IntegrateAtmosphereSegment(ro, rd, distKm, params.Atmo, transLut, msLut, 12u, T);
                meanTrans = dot(T, make_float3(0.3333f));
            };
            aerialVol.write(tid, make_float4(inScatter.x, inScatter.y, inScatter.z, saturate(meanTrans)));
        };
    };
    return compiler::CompileLuisaComputeKernel<AtmosphereAerialSignature>(target, kernel, out, error);
}

}  // namespace

compiler::LuisaComputeShaderDesc<TurquinLutSignature> TurquinMultiScatterLutShaderDesc() noexcept {
    return {"luciora:titan/turquin_lut", &CompileTurquinMultiScatterLut};
}

compiler::LuisaComputeShaderDesc<AtmosphereTransmittanceSignature> AtmosphereTransmittanceShaderDesc() noexcept {
    return {"luciora:titan/atmo_transmittance", &CompileAtmosphereTransmittance};
}

compiler::LuisaComputeShaderDesc<AtmosphereMultiScatterSignature> AtmosphereMultiScatterShaderDesc() noexcept {
    return {"luciora:titan/atmo_multi_scatter", &CompileAtmosphereMultiScatter};
}

compiler::LuisaComputeShaderDesc<AtmosphereSkyViewSignature> AtmosphereSkyViewShaderDesc() noexcept {
    return {"luciora:titan/atmo_sky_view", &CompileAtmosphereSkyView};
}

compiler::LuisaComputeShaderDesc<AtmosphereAerialSignature> AtmosphereAerialPerspectiveShaderDesc() noexcept {
    return {"luciora:titan/atmo_aerial_3d", &CompileAtmosphereAerialPerspective};
}

}  // namespace luciora::shaders
