#ifndef LUCIORA_URP_SHEEN
#define LUCIORA_URP_SHEEN
#include "urp/energy.hlsli"

// XY integrate the Charlie lobe under uniform and film-weighted
// illumination. Z is the cosine average, W the reciprocal peak bound.
float4 urpSheenEnergy(float nv, float roughness) {
    return urpEnergyColumn(129 + 63 * saturate(nv), roughness);
}

float3 urpSheenMoment(float3 albedo, float3 fibre, float weight, float energy, float filtered, float escape) {
    return fibre * filtered + albedo * (weight - energy) * escape;
}

float3 urpFabricResponse(UrpSurface s, float nv, float film) {
    float4 view = urpSheenEnergy(nv, s.roughness);
    float3 fibre = sqrt(saturate(s.albedo));
    float3 response = lerp(s.albedo, fibre, view.x);
    if (s.coat <= 0) return response;
    // The broad fibre reflection contributes to the environment fill.
    // Integrate all internal bounces exactly as for the GGX substrate.
    float4 m = urpEnergyColumn(193, s.roughness);
    float3 returned = urpSheenMoment(s.albedo, fibre, 1, view.x, view.y, m.w);
    float3 mean = urpSheenMoment(s.albedo, fibre, m.z, m.x, m.y, m.w);
    float3 absorption = (1 - fibre) * m.x + (1 - s.albedo) * (m.z - m.x);
    float3 lost = saturate(absorption / max(1e-5, m.z - mean));
    return lerp(response, (1 - film) * max(0, response - returned * lost), s.coat);
}

// Each fibre-covered patch scatters the remainder into the fabric.
// The two escape factors are normalized by their cosine integral.
float3 urpFabricLight(UrpSurface s, float nv, float nl, float nh, float burley, float crossing) {
    float4 view = urpSheenEnergy(nv, s.roughness);
    float4 light = urpSheenEnergy(nl, s.roughness);
    float3 fibre = sqrt(saturate(s.albedo));
    float3 sheen = fibre * (view.w * urpCharlie(nv, nl, nh * nh, s.roughness));
    float substrate = (1 - view.x) * (1 - light.x) / max(1e-5, 1 - view.z);
    float3 result = sheen + s.albedo * (burley * substrate);
    if (s.coat <= 0) return result * nl;
    float4 m = urpEnergyColumn(193, s.roughness);
    float3 v = urpSheenMoment(s.albedo, fibre, 1, view.x, view.y, m.w);
    float3 l = urpSheenMoment(s.albedo, fibre, 1, light.x, light.y, m.w);
    float3 mean = urpSheenMoment(s.albedo, fibre, m.z, m.x, m.y, m.w);
    float3 internal = v * l / max(1e-5, m.z - mean);
    return lerp(result, (result + internal) * crossing, s.coat) * nl;
}
#endif
