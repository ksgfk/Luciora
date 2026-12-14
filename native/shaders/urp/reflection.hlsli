#ifndef LUCIORA_URP_REFLECTION
#define LUCIORA_URP_REFLECTION
#include "urp/radiance.hlsli"

#include "urp/probe.hlsli"
#include "urp/reflection_footprint.hlsli"
VK_BINDING(14, 0) Texture2D<float> UrpDepthPyramid : register(t14, space0);

// Sample the distribution of visible GGX microfacets in the stretched tangent frame.
float3 urpGlossyRay(float3 n, float3 v, float roughness, float2 random) {
    float3x3 basis = urpTangentSpace(n);
    float3 local = mul(basis, v);
    float alpha = roughness * roughness;
    float3 eye = normalize(float3(alpha * local.xy, max(.001, local.z)));
    float3 tangent = eye.z < .99999 ? normalize(float3(-eye.y, eye.x, 0)) : float3(1, 0, 0);
    float2 disk = urpDisk(random);
    disk.y = lerp(sqrt(saturate(1 - disk.x * disk.x)), disk.y, .5 + .5 * eye.z);
    float3 normal = disk.x * tangent + disk.y * cross(eye, tangent) + sqrt(saturate(1 - dot(disk, disk))) * eye;
    float3 halfVector = mul(normalize(float3(alpha * normal.xy, max(0, normal.z))), basis);
    float3 reflected = reflect(-v, halfVector);
    return dot(reflected, n) > 0 ? reflected : reflect(-v, n);
}

float3 urpCone(Texture2D<float4> scene, float2 hit, float3 crossing, float2 slope, float3 p, float roughness, float3 fallback) {
    int2 at = int2(hit * ViewportRect.xy);
    float2 center = crossing.xy * ViewportRect.xy;
    float3 q = urpPosition(float3(center, crossing.z));
    float travel = length(q - p);
    float footprint = .5 * abs(Proj[1][1]) * ViewportRect.y * travel / max(.1, length(q));
    float radius = clamp(footprint * roughness * roughness, .5, 16);
    float3 sum = scene.Load(int3(at, 0)).rgb;
    float count = 1;
    [unroll]
    for (uint i = 0; i < 4; ++i) {
        float2 tap = crossing.xy + float2((i & 1) ? .65 : -.65, (i & 2) ? .65 : -.65) * radius * ViewportRect.zw;
        if (any(tap <= 0) || any(tap >= 1)) continue;
        int2 pixel = int2(tap * ViewportRect.xy);
        float d = UrpDepthPyramid.Load(int3(pixel, 0));
        float expected = crossing.z + dot(slope, pixel + .5 - center);
        float w = expected > 0 ? saturate(1 - abs(d - expected) / (.07 * expected)) : 0;
        sum += w * scene.Load(int3(pixel, 0)).rgb;
        count += w;
    }
    float2 border = min(hit, 1 - hit);
    float confidence = smoothstep(.002, .06, min(border.x, border.y)) * (1 - smoothstep(40, 72, travel));
    // Hi-Z selected the opaque reflector's image. Its path can still
    // cross panes, ice or water that did not write the opaque depth.
    float3 through = 1;
    [branch]
    if (confidence > 0 && (ViewEffects & (LC_LIGHT_GEOMETRY | LC_WATER_COLUMNS)))
        through = urpLightPath(p, q, false);
    return lerp(fallback, (sum / count) * through, confidence);
}

// Project the median GGX reflection cone through the hit plane. Accumulate
// occupied radiance and unoccluded sky with the same quadrature weights.
// Reject foreground depths on silhouettes before combining the samples.
float4 urpInterfaceReflection(Texture2D<float4> scene, float3 p, float3 ray, float3 normal, float roughness) {
    float3 crossing;
    float2 hit, slope;
    bool covered = urpTraceRay(UrpDepthPyramid, p, ray * 72, .12 + .28 * roughness, 64, true, hit, crossing, slope);
    if (crossing.z <= 0) return 0;
    float2 center = crossing.xy * ViewportRect.xy;
    float3 q = urpPosition(float3(center, crossing.z));
    float travel = length(q - p);
    float4 axes = urpReflectionAxes(crossing, slope, q, travel, ray, normal, roughness * roughness, 12);
    float radius = length(axes.xy);
    float2 border = min(crossing.xy, 1 - crossing.xy);
    float confidence = smoothstep(.002, .06, min(border.x, border.y)) * (1 - smoothstep(40, 72, travel));
    if (radius <= .5) {
        if (!covered) return 0;
        return confidence * float4(scene.Load(int3(int2(hit * ViewportRect.xy), 0)).rgb, 1);
    }
    float4 sum = 0;
    float weight = 0;
    // Four inner rays and eight outer rays on the projected disk.
    static const float2 taps[12] = {
        float2(.32, 0), float2(-.32, 0), float2(0, .32), float2(0, -.32),
        float2(.30, .72), float2(.30, -.72), float2(-.30, .72), float2(-.30, -.72),
        float2(.72, .30), float2(.72, -.30), float2(-.72, .30), float2(-.72, -.30)
    };
    [unroll]
    for (uint i = 0; i < 12; ++i) {
        float2 offset = axes.xy * taps[i].x + axes.zw * taps[i].y;
        int2 tap = clamp(int2(center + offset), 0, int2(ViewportRect.xy) - 1);
        float depth = UrpDepthPyramid.Load(int3(tap, 0));
        float expected = crossing.z + dot(slope, tap + .5 - center);
        float ratio = expected > 0 ? depth / expected : 0;
        // Keep taps within 4% of the depth, taper to zero over the next 12%.
        float validity = 1 - smoothstep(1.04, 1.16, ratio);
        float overlap = smoothstep(.84, .96, ratio);
        float w = (i < 4 ? 2 : 1) * validity;
        sum += w * overlap * float4(scene.Load(int3(tap, 0)).rgb, 1);
        weight += w;
    }
    float4 filtered = sum / max(.001, weight);
    if (covered) {
        float3 centerColor = scene.Load(int3(int2(hit * ViewportRect.xy), 0)).rgb;
        filtered = lerp(float4(centerColor, 1), filtered, smoothstep(.5, 1.5, radius) * saturate(weight));
    } else {
        confidence *= smoothstep(.5, 1.5, radius) * saturate(weight);
    }
    return confidence * filtered;
}

float3 urpReflectedRadiance(Texture2D<float4> scene, float3 p, float3 ray, float roughness, float3 fallback) {
    float2 hit, slope;
    float3 crossing;
    if (!urpTraceRay(UrpDepthPyramid, p, ray * 72, .12 + .28 * roughness, 64, true, hit, crossing, slope)) return fallback;
    return urpCone(scene, hit, crossing, slope, p, roughness, fallback);
}
#endif
