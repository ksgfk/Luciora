#include "urp/atmosphere.hlsli"
#include "urp/froxel.hlsli"
VK_BINDING(0, 2) Texture3D<float4> Scattering : register(t0, space2);
VK_BINDING(1, 2) VK_IMAGE_FORMAT("rgba16f") RWTexture2D<float4> Integrated : register(u1, space2);

[shader("compute")]
[numthreads(8, 8, 1)]
void CSMain(uint3 cell : SV_DispatchThreadID) {
    if (any(cell.xy >= URP_FOG_GRID.xy)) return;
    float2 uv = (cell.xy + .5) / URP_FOG_GRID.xy;
    float3 ray = urpSafeUnit(urpPosition(float3(uv * ViewportRect.xy, .5)));
    float scale = rcp(max(.01, -mul((float3x3)ViewRotation, ray).z));
    UrpFogPath path = (UrpFogPath)0;
    path.air = 1;
    path.throughput = 1;
    float spectral = WorldMedium == 1 ? urpEyeColumnWeight() : 0;
    UrpWaterMedium exterior = urpWaterMedium(WaterTint, Turbidity);
    float horizon = 48 / max(abs(ray.x), max(abs(ray.y), abs(ray.z)));
    bool connected = spectral > 0;
    float start = 0;
    [loop]
    for (uint z = 0; z < URP_FOG_GRID.z; ++z) {
        float end = scale * urpFogBoundary(z + 1);
        float4 field = Scattering.Load(int4(cell.xy, z, 0));
        if (field.a < 0) {
            Integrated[urpFogOrigin(z) + cell.xy] = float4(path.source, path.air);
            continue;
        }
        float distance = end - start;
        [branch]
        if (spectral > 0) {
            float3 liquid = 0;
            // Advance along the camera ray once. When the interval
            // reaches air, a deeper pool belongs to its own interface.
            if (connected) {
                if (start < horizon) {
                    UrpWaterTransfer interval = urpWetSegment(ray * start, ray, distance, exterior, true);
                    liquid = interval.opticalDepth;
                    connected = !interval.exited;
                } else {
                    liquid = (exterior.absorption + exterior.scattering) * distance;
                }
            }
            urpFogInterval(path, field, distance, liquid * spectral);
        } else {
            float attenuation = exp(-field.a * distance);
            path.source += path.air * field.rgb * ((1 - attenuation) / max(.000001, field.a));
            path.air *= attenuation;
        }
        Integrated[urpFogOrigin(z) + cell.xy] = float4(path.source, path.air);
        start = end;
    }
}
