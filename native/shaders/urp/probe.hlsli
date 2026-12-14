#ifndef LUCIORA_URP_PROBE
#define LUCIORA_URP_PROBE
#include "urp/probe_coordinates.hlsli"

VK_BINDING(6, 0) Texture2D<float4> UrpSkyProbe : register(t6, space0);

float3 urpProbe(float3 direction, float roughness, float sky) {
    float3 incoming = urpLowerRadiance(direction.y);
    if ((ViewEffects & LC_SKY_PROBE) && direction.y > -.25) {
        float3 disk = UrpSkyProbe.SampleLevel(LinearClampSampler, urpProbeUv(direction), urpProbeLod(roughness)).rgb;
        incoming = lerp(incoming, disk, smoothstep(-.25, 0, direction.y));
    }
    float gate = WorldEnvironment == LC_SURFACE ? sky * (.28 + .72 * sky) : 1;
    return incoming * gate;
}
#endif
