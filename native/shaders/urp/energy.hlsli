#ifndef LUCIORA_URP_ENERGY
#define LUCIORA_URP_ENERGY
// Align the fixed dielectric film with one integration row.
static const float URP_COAT_WIDTH = 10.0 / 63;
static const float URP_COAT_F0 = .04;

#ifndef URP_BAKE_ENERGY
#include "common/per_view.hlsli"

VK_BINDING(16, 0) Texture2D<float4> UrpGgxEnergy : register(t16, space0);

// Two GGX integrals, their two-sided moment, then the fibre integrals.
// The row coordinate is perceptual roughness throughout.
float4 urpEnergyColumn(float x, float roughness) {
    float2 uv = (float2(x, saturate(roughness) * 63) + .5) / float2(194, 64);
#ifdef URP_LEGACY
    return UrpGgxEnergy.SampleLevel(LightmapSampler, uv, 0);
#else
    return UrpGgxEnergy.SampleLevel(LinearClampSampler, uv, 0);
#endif
}

float4 urpEnergy(float nv, float roughness) {
    return urpEnergyColumn(saturate(nv) * 63, roughness);
}

float4 urpWeightedEnergy(float nv, float roughness) {
    return urpEnergyColumn(64 + saturate(nv) * 63, roughness);
}
#endif

// pi times the Charlie distribution with Ashikhmin visibility.
float urpCharlie(float nv, float nl, float nh2, float roughness) {
    float power = .5 / max(.05, roughness);
    return (power + 1) * pow(saturate(1 - nh2), power) * .25 / max(.0001, nl + nv - nl * nv);
}

// After the first miss, repeated facet interactions form a geometric series.
// The cosine integral of Schlick Fresnel is F0 + (1 - F0) / 21.
float3 urpRepeatedFresnel(float3 f0, float average) {
    float3 f = lerp(f0, 1, 1.0 / 21);
    return average * f * f / max(.0001, 1 - f * (1 - average));
}

float3 urpEnvironmentResponse(float3 f0, float4 e) {
    return f0 * (e.x - e.y) + e.y + urpRepeatedFresnel(f0, e.z) * (1 - e.x);
}

// Reciprocal Kulla-Conty lobe, scaled by pi for the renderer's irradiance units.
float3 urpMultipleScatter(float3 f0, float4 view, float light) {
    float escape = (1 - view.x) * (1 - light) / max(.0001, 1 - view.z);
    return urpRepeatedFresnel(f0, view.z) * escape;
}

#endif
