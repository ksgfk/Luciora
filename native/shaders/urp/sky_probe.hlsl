#include "urp/probe_coordinates.hlsli"
#include "urp/clouds.hlsli"
#include "urp/sky_radiance.hlsli"
VK_BINDING(0, 2) VK_IMAGE_FORMAT("rgba16f") RWTexture2D<float4> SkyDisk : register(u0, space2);

float3 radiance(float2 pixel, float3 ray, float solidAngle) {
    float3 ground = urpLowerRadiance(ray.y);
    if (ray.y <= 0) return ground;
    // The direct GGX lobe already integrates the solar emitter. Keep only the
    // atmospheric halo in the probe so glossy samples do not hit a second sun.
    float3 sky = urpSkyRadiance(ray, false, solidAngle);
    if (WorldEnvironment == LC_SURFACE && (WorldFlags & LC_WORLD_CLOUDS)) {
        float cloudDepth;
        float4 cloud = cloudLayer(ray, pixel, 0, urpCloudSegment(ray, URP_CLOUD_RANGE), cloudDepth);
        sky = cloud.rgb + sky * (1 - cloud.a);
    }
    return lerp(ground, sky, smoothstep(0, .08, ray.y));
}

[shader("compute")]
[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    uint w, h;
    SkyDisk.GetDimensions(w, h);
    if (any(id.xy >= uint2(w, h))) return;
    float2 pixel = id.xy + .5;
    float3 ray = urpProbeRay(pixel / float2(w, h));
    // The equal-area disk has a Jacobian of two steradians per unit area.
    float solidAngle = 8 * URP_PROBE_RADIUS * URP_PROBE_RADIUS / (w * h);
    SkyDisk[id.xy] = float4(radiance(pixel, ray, solidAngle), 1);
}
