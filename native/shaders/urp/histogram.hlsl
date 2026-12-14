#include <core/platform.hlsli>

VK_BINDING(0, 2) Texture2D<float4> Radiance : register(t0, space2);
VK_BINDING(1, 2) RWStructuredBuffer<uint> Histogram : register(u1, space2);
groupshared uint bins[256];

[shader("compute")]
[numthreads(16, 16, 1)]
void CSMain(uint3 thread : SV_DispatchThreadID, uint lane : SV_GroupIndex) {
    bins[lane] = 0;
    GroupMemoryBarrierWithGroupSync();

    uint2 size;
    Radiance.GetDimensions(size.x, size.y);
    uint2 base = thread.xy * 2;
    if (all(base < size)) {
        // Each 2x2 footprint votes for its mean luminance. Clamp the last
        // footprint on odd dimensions, weighting it by its actual area.
        uint2 end = min(base + 1, size - 1);
        float3 rgb = Radiance.Load(int3(base, 0)).rgb + Radiance.Load(int3(end, 0)).rgb;
        rgb += Radiance.Load(int3(base.x, end.y, 0)).rgb + Radiance.Load(int3(end.x, base.y, 0)).rgb;
        float y = dot(.25 * rgb, float3(.2126, .7152, .0722));
        uint bin = min(255u, uint((max(-12, log2(max(y, 1e-6))) + 12) * (256.0 / 20)));
        float2 p = (base + end + 1.0) / size - 1.0;
        uint weight = 1 + uint(round(3 * saturate(1 - dot(p, p))));
        uint2 count = end + 1 - base;
        InterlockedAdd(bins[bin], count.x * count.y * weight);
    }
    GroupMemoryBarrierWithGroupSync();
    if (bins[lane] > 0) InterlockedAdd(Histogram[lane], bins[lane]);
}
