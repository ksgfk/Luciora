#ifndef LUCIORA_URP_WATER_MEDIUM
#define LUCIORA_URP_WATER_MEDIUM
#include "common/per_view.hlsli"

struct UrpWaterMedium {
    float3 absorption;
    float3 scattering;
    float3 response;
};

// Coefficients in inverse blocks. MC's biome tint is the chromatic constraint on
// diffuse return, not a multiplier on every refracted texel.
UrpWaterMedium urpWaterMedium(float3 tint, float suspended) {
    float sediment = suspended * suspended;
    float3 chroma = saturate(tint / max(.01, max(tint.r, max(tint.g, tint.b))));
    float3 water = float3(.256, .043, .017) * (1.25 - .59 * chroma);
    float3 organics = float3(.16, .10, .38) * (1.2 - .55 * chroma);
    UrpWaterMedium medium;
    medium.absorption = lerp(water, organics, sediment);
    medium.scattering = (.012 + .095 * suspended + .42 * sediment) * (.56 + .44 * chroma);
    // The strongly forward-scattered component does not return towards the interface.
    float3 reduced = medium.scattering * (1 - .78 * suspended);
    float3 albedo = reduced / (medium.absorption + reduced);
    // Isotropic two-stream diffuse reflectance of an optically thick column.
    float3 k = sqrt(1 - albedo);
    medium.response = (1 - k) / (1 + k) * (.45 + .55 * chroma);
    return medium;
}

float3 urpWaterPath(UrpWaterMedium water, float distance, float3 behind, float3 irradiance) {
    float3 transmittance = exp(-(water.absorption + water.scattering) * max(0, distance));
    return lerp(water.response * irradiance, behind, transmittance);
}

float urpDielectric(float nv, float eta) {
    float cos2 = 1 - eta * eta * (1 - nv * nv);
    if (cos2 <= 0) return 1;
    float ct = sqrt(cos2);
    float rs = (eta * nv - ct) / max(.00001, eta * nv + ct);
    float rp = (nv - eta * ct) / max(.00001, nv + eta * ct);
    return .5 * (rs * rs + rp * rp);
}
#endif
