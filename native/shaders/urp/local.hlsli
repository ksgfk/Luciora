#ifndef LUCIORA_URP_LOCAL
#define LUCIORA_URP_LOCAL
#include "urp/atmosphere.hlsli"
#include "urp/brdf.hlsli"
#include "urp/clusters.hlsli"
#include "urp/point_shadow.hlsli"
#ifdef URP_LOCAL_CONTACT
#include "urp/trace.hlsli"
#endif

float3 urpLocalVisibility(uint index, UrpLight source, float3 p, float3 d, float3 n, float block, float3 exterior = 0) {
    float visibility = 1;
    if (!(source.flags & (1 | 32 | 64))) {
        // Compare the propagated block light with the shortest unobstructed Manhattan path.
        float expected = max(1, source.radius - 1 - dot(abs(d), 1));
        visibility = saturate(15 * block / expected);
        if (visibility <= 0) return 0;
    }
    return visibility * urpPointVisibility(index, p, d, n, exterior);
}

// Finite emitter radius broadens the specular lobe in its near field.
float urpEmitterRoughness(float roughness, float r2, UrpLight source) {
    float alpha = (source.flags & (7 << 7)) ? source.phase * rsqrt(source.phase * source.phase + r2) : .12 * rsqrt(.25 + r2);
    return max(roughness, sqrt(alpha));
}

float3 urpClusterLighting(float3 p, float3 n, UrpSurface surface, float block) {
    bool emitter = block < 0;
    if (emitter) block = -block - 1;
    bool hand = (WorldFlags & LC_WORLD_HAND) != 0;
#ifdef URP_DEFERRED_LIGHTS
    hand = false;
#endif
    UrpLightCursor cursor = urpLightsAt(p, hand);
    float3 v = urpSafeUnit(-p);
    float3 sum = 0;
    uint index;
    [loop]
    while (urpNextLight(cursor, index)) {
        UrpLight source = UrpLights[index];
        if (emitter && (source.flags & 8)) continue;
        float3 d = urpLightVector(source, p);
        float r2 = dot(d, d);
        if (r2 >= source.radius * source.radius) continue;
        float3 l = d * rsqrt(max(.0001, r2));
        bool behind = dot(n, l) <= 0;
        if (behind && surface.transmission == 0) continue;
        float3 receiver = behind ? -n : n;
        float3 visibility = urpLocalVisibility(index, source, p, d, receiver, block);
        if (!any(visibility > 0)) continue;
        float3 radiance = urpLightRadiance(source, r2);
#ifdef URP_LOCAL_CONTACT
        // The screen only contains the camera-facing side of this sheet.
        // Behind it the voxel path and light-space shadow map own visibility.
        if (!behind && r2 > .16 && dot(radiance, 1) > .02 && !(source.flags & 2)) {
            float offset = max(.012, .65 * length(p) * ViewportRect.w);
            float3 ray = l * min(sqrt(r2) - .28, 5);
            float2 hit;
            if (urpTrace(DepthPyramid, p + receiver * offset, ray, max(.09, offset * 3), URP_CONTACT_BUDGET, hit)) continue;
        }
#endif
        UrpSurface local = surface;
        local.roughness = urpEmitterRoughness(local.roughness, r2, source);
        float film = urpEmitterRoughness(URP_COAT_WIDTH, r2, source);
        sum += urpDirect(local, n, v, l, film) * radiance * visibility;
    }
    return sum;
}
#endif
