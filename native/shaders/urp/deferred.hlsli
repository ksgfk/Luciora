#ifndef LUCIORA_URP_DEFERRED
#define LUCIORA_URP_DEFERRED
#include "urp/atmosphere.hlsli"
#include "urp/surface_channels.hlsli"
#include "urp/geometry.hlsli"

bool urpHasSurface(float stamp, float distance) {
    // A colour attachment may truncate to binary16. Allow one full ULP at a power of
    // two plus the error of perspective interpolation and device-depth reconstruction.
    return stamp > 0 && abs(stamp - distance) <= max(.002, (1.125 / 1024) * distance);
}

UrpSurface urpSurfaceFromBuffer(float4 base, float roughness, uint channels, float frostSheen) {
    UrpSurface surface = (UrpSurface)0;
    surface.albedo = base.rgb * base.rgb;
    urpSurfaceChannels(surface, channels, frostSheen);
    urpOptics(surface, uint(round(base.a * 255)));
    surface.roughness = roughness;
    return surface;
}

float3 urpDiffuseBounce(float3 albedo, float visibility) {
    // Repeated diffuse returns form a bounded geometric series in a closed cavity.
    return saturate(visibility / max(.05, 1 - albedo * (1 - visibility)));
}
#endif
