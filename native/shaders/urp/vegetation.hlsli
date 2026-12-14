#ifndef LUCIORA_URP_VEGETATION
#define LUCIORA_URP_VEGETATION
#include "urp/waves.hlsli"

// Sky visibility and the root weight are identical in the primary and shadow vertex fetches.
float3 urpBendOffset(float3 p, uint material, float vertexHeight, float sky, uint fluid,
                     float3 weather, float3 cameraDelta) {
    // The field is world-anchored. Only the distance fade follows the eye.
    float3 relative = p + cameraDelta;
    uint kind = material & 255;
    if (WorldEnvironment != LC_SURFACE || dot(relative, relative) > 4096 || (!urpFoliage(kind) || kind == URP_LICHEN)) return 0;
    float2 weights = float2((material >> 18) & 3, (material >> 20) & 3) / 3;
    float bend = kind == URP_LEAF ? .18 : lerp(weights.x, weights.y, saturate(vertexHeight));
    if (!fluid) bend *= smoothstep(.04, .8, sky);
    if (bend < .001) return 0;
    float2 q = (float2(CameraBlock.xz & 255) + CameraFraction.xz + p.xz) * (6.2831853 / 256);
    float t = frac(weather.x * (5.0 / 1024.0)) * 6.2831853;
    float gust = .5 + .5 * sin(dot(q, float2(8, 5)) - t * 26 + sin(dot(q, float2(2, -3)) + t * 13));
    float swish = sin(dot(q, float2(19, 13)) - t * 81 + 1.5 * gust);
    float lateral = sin(dot(q, float2(-17, 9)) - t * 103);
    float2 sway = float2(.34 + .66 * swish, .22 + .40 * lateral) * (.36 + .64 * gust);
    float strength = (.093 + weather.y * .116 + weather.z * .1) * (1 - smoothstep(36, 64, length(relative)));
    if (fluid) {
        float2 current = urpFlow(fluid);
        sway = current + .68 * sway;
        strength = .12 * (1 - smoothstep(36, 64, length(relative)));
    }
    float3 offset;
    offset.xz = strength * bend * sway;
    offset.y = -.5 * strength * strength * bend * dot(sway, sway);
    return offset;
}

float3 urpBend(float3 p, uint material, float vertexHeight, float sky, uint fluid) {
    return p + urpBendOffset(p, material, vertexHeight, sky, fluid, float3(WorldSeconds, KeyLightRain.w, Thunder), 0);
}
#endif
