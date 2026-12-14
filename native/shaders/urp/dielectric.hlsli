#ifndef LUCIORA_URP_DIELECTRIC
#define LUCIORA_URP_DIELECTRIC
#include "urp/material.hlsli"
#include "urp/atmosphere.hlsli"

// The distance between the two nearest cellular sites collapses at a
// fracture. World-space layers are sampled along the refracted interior ray.
float urpFracture(float2 q, float width) {
    int2 cell = int2(floor(q));
    float first = 8, second = 8;
    [unroll]
    for (int i = 0; i < 9; ++i) {
        int2 offset = int2(i % 3, i / 3) - 1;
        float2 seed = float2(urpHash(cell + offset), urpHash(cell + offset + int2(79, 23)));
        float2 r = offset + .16 + .68 * seed - frac(q);
        float d = dot(r, r);
        second = min(second, max(first, d));
        first = min(first, d);
    }
    return 1 - smoothstep(.002, width, sqrt(second) - sqrt(first));
}

float urpIceFissure(float3 p, float3 n) {
    float distance = length(p);
    if (distance > 32) return 0;
    float3 ray = refract(urpSafeUnit(p), n, 1 / 1.31);
    float3 q = float3(CameraBlock & 255) + CameraFraction + p;
    float2 scale = abs(n.y) > .5 ? ray.xz : abs(n.z) > .5 ? ray.xy : ray.zy;
    float2 face = abs(n.y) > .5 ? q.xz : abs(n.z) > .5 ? q.xy : q.zy;
    scale /= max(.1, -dot(n, ray));
    float footprint = min(.1, distance / max(1, ViewportRect.y * abs(Proj[1][1])));
    float shallow = urpFracture(face * 2 + scale * .22, .023 + footprint * 4);
    float deep = urpFracture(face + scale * .42 + 51, .018 + footprint * 2);
    return (.21 * shallow + .13 * deep) * (1 - smoothstep(8, 32, distance)) / (1 + 95 * footprint);
}

#ifdef URP_SCREEN_WATER
#include "urp/water.hlsli"

float3 urpSlabRadiance(UrpBoundary boundary, UrpSurface surface, float3 lit, float3 p, float3 n, float sky, UrpTransport path) {
    float3 incident = urpSafeUnit(p);
    float3 reflected = reflect(incident, n);
    lit *= path.T;
    float3 reflection = path.T * urpProbe(reflected, surface.roughness, sky);
    float3 absorbed = max(0, 1 - boundary.reflection - boundary.through);
    float3 transmitted = max(0, boundary.through - (1 - boundary.opacity));
    float3 result = absorbed * lit;
    uint w, h;
    UrpOpaqueScene.GetDimensions(w, h);
    if ((ViewEffects & LC_SSR) && w == uint(ViewportRect.x) && h == uint(ViewportRect.y)) {
        float4 source = urpOpaque(urpScreen(p));
        float travel = min(boundary.distance, max(0, source.a - length(p)));
        float3 exitPoint = p + travel * refract(incident, n, boundary.eta);
        float2 uv;
        if (travel > .01 && urpTrace(UrpDepthPyramid, exitPoint, incident * 56, .12, 40, uv)) {
            float4 sampleValue = urpOpaque(uv);
            float2 margin = min(uv, 1 - uv);
            float confidence = smoothstep(0, .035, min(margin.x, margin.y));
            if (sampleValue.a > length(exitPoint))
                source.rgb = lerp(source.rgb, sampleValue.rgb, confidence);
        }
        result += transmitted * urpThroughInterface(path, source.rgb);
        if (length(p) < 72) {
            float4 traced = urpInterfaceReflection(UrpOpaqueScene, p + n * .03, reflected, n, surface.roughness);
            float3 incoming = traced.rgb + (1 - traced.a) * (path.S + reflection);
            reflection = lerp(urpThroughInterface(path, incoming), reflection, smoothstep(48, 72, length(p)));
        }
    } else {
        result += transmitted * lit;
    }
    return path.S + (result + boundary.reflection * reflection) / max(.001, boundary.opacity);
}
#endif
#endif
