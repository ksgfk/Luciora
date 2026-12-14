#ifndef LUCIORA_URP_PROBE_COORDINATES
#define LUCIORA_URP_PROBE_COORDINATES
#include "common/per_view.hlsli"

// Lambert azimuthal equal-area map about +Y. Radius 1 is the horizon.
// The apron extends below it, keeping the specular footprint continuous.
static const float URP_PROBE_RADIUS = 1.125;

float3 urpProbeRay(float2 uv) {
    float2 p = (2 * uv - 1) * URP_PROBE_RADIUS;
    float r2 = min(1.5, dot(p, p));
    p *= rsqrt(max(1, dot(p, p) / 1.5));
    float2 xz = p * sqrt(2 - r2);
    return float3(xz.x, 1 - r2, xz.y);
}

float2 urpProbeUv(float3 ray) {
    return .5 + ray.xz * ((.5 / URP_PROBE_RADIUS) * rsqrt(max(.0001, 1 + ray.y)));
}

float3 urpLowerRadiance(float elevation) {
    return lerp(GroundBounce.rgb, AmbientSky.rgb, saturate(.5 + .5 * elevation));
}

// alpha = roughness squared. Levels 1..5 cover roughness 1/8 to 1.
// Below the first lobe interpolate in slope width towards the exact mirror.
float urpProbeLod(float roughness) {
    float alpha = saturate(roughness * roughness);
    return alpha <= 1.0 / 64 ? alpha * 64 : 5 + (2.0 / 3) * log2(max(.0001, alpha));
}
#endif
