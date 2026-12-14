#ifndef LUCIORA_URP_RADIANCE
#define LUCIORA_URP_RADIANCE
#include "urp/trace.hlsli"
#include "urp/deferred.hlsli"
#include "urp/noise.hlsli"
#include "urp/history_lookup.hlsli"
#include "urp/foliage_motion.hlsli"

float2 urpPreviousUv(float3 previous, out bool valid) {
    float4 projected = mul(PrevViewProj, float4(previous, 1));
    float2 uv = .5 + .5 * projected.xy / max(.001, projected.w);
    uv += PreviousJitter * ViewportRect.zw;
    valid = projected.w > 0 && all(uv > 0) && all(uv < 1);
    return uv;
}

float3 urpPreviousRadiance(Texture2D<float4> history, float3 previous, float3 current) {
    bool valid;
    float2 uv = urpPreviousUv(previous, valid);
    if (!valid) return current;
    float distance = length(previous);
    float4 old = urpHistoryRadiance(history, uv * ViewportRect.xy, int2(ViewportRect.xy), distance, max(.04, distance * .012));
    if (old.a <= 0) return current;
    // A hit on a newly exposed source must not borrow a stale flash from the previous frame.
    float3 ceiling = 2 * current + .05;
    return lerp(current, clamp(old.rgb / old.a, .5 * current, ceiling), .62 * old.a);
}

float3x3 urpTangentSpace(float3 n) {
    float3 x = normalize(cross(abs(n.y) > .95 ? float3(1, 0, 0) : float3(0, 1, 0), n));
    return float3x3(x, cross(n, x), n);
}

float2 urpDisk(float2 random) {
    float phi = random.x * 6.2831853;
    return float2(cos(phi), sin(phi)) * sqrt(random.y);
}
#endif
