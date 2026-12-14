#include "urp/probe_coordinates.hlsli"
VK_BINDING(0, 2) VK_IMAGE_FORMAT("rgba16f") RWTexture2D<float4> Sky : register(u0, space2);

[shader("compute")]
[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    uint w, h;
    Sky.GetDimensions(w, h);
    float3 ray = urpProbeRay((id.xy + .5) / float2(w, h));
    // A bright zenith cap, uniform radiance and a linear vertical gradient.
    Sky[id.xy] = float4(ray.y > .94 ? 1 : 0, .75, .5 + .5 * ray.y, 1);
}
