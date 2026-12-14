#include "common/per_view.hlsli"

struct Candidate {
    uint4 draw;
    int4 instanceAndOrigin;
};
struct Params {
    uint count;
    float extent;
    uint2 padding;
};
VK_PUSH_CONSTANT ConstantBuffer<Params> Cull : register(b1);
VK_BINDING(0, 2) Texture2D<float> Occluders : register(t0, space2);
VK_BINDING(1, 2) StructuredBuffer<Candidate> Draws : register(t1, space2);
VK_BINDING(2, 2) RWStructuredBuffer<uint> Arguments : register(u2, space2);

bool urpHidden(int3 origin) {
    float3 center = (origin - CameraBlock) + (8.0 - CameraFraction);
    float4 c = mul(ViewProj, float4(center, 1));
    float4 x = mul(ViewProj, float4(Cull.extent, 0, 0, 0));
    float4 y = mul(ViewProj, float4(0, Cull.extent, 0, 0));
    float4 z = mul(ViewProj, float4(0, 0, Cull.extent, 0));
    // Keep any box containing the eye or intersecting the near plane. Its
    // un-clipped corner projections cannot bound the raster footprint.
    if (c.w <= abs(x.w) + abs(y.w) + abs(z.w)) return false;
    float2 lo = 1, hi = 0;
    float nearest = 0;
    [unroll]
    for (uint i = 0; i < 8; ++i) {
        float4 clip = c + (i & 1 ? x : -x) + (i & 2 ? y : -y) + (i & 4 ? z : -z);
        float3 ndc = clip.xyz / clip.w;
        lo = min(lo, ndc.xy * .5 + .5);
        hi = max(hi, ndc.xy * .5 + .5);
        nearest = max(nearest, ndc.z);
    }
    if (nearest >= 1) return false;
    lo = saturate(lo - ViewportRect.zw);
    hi = saturate(hi + ViewportRect.zw);
    uint2 size;
    uint levels;
    Occluders.GetDimensions(0, size.x, size.y, levels);
    float2 span = (hi - lo) * size;
    uint lod = min(levels - 1, uint(ceil(log2(max(1, max(span.x, span.y))))));
    size = max(1, size >> lod);
    uint2 first = min(uint2(lo * size), size - 1);
    uint2 last = min(uint2(hi * size), size - 1);
    // Four corners cover the whole rectangle when each span is <= 1 texel.
    if (any(last > first + 1)) return false;
    float a = min(Occluders.Load(int3(first, lod)), Occluders.Load(int3(last, lod)));
    float b = min(Occluders.Load(int3(first.x, last.y, lod)), Occluders.Load(int3(last.x, first.y, lod)));
    return min(a, b) > nearest * (1 + 16 * 1.192092896e-7);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    uint i = id.x + id.y * 65535u * 64u;
    if (i >= Cull.count) return;
    Candidate item = Draws[i];
    // Preserve batch offsets, index order and base instance on both backends.
    // One test cannot hide multiple placements of the same mesh.
    if (item.draw.x && item.draw.y == 1 && urpHidden(item.instanceAndOrigin.yzw)) item.draw.x = 0;
    Arguments[5 * i] = item.draw.x;
    Arguments[5 * i + 1] = item.draw.y;
    Arguments[5 * i + 2] = item.draw.z;
    Arguments[5 * i + 3] = item.draw.w;
    Arguments[5 * i + 4] = asuint(item.instanceAndOrigin.x);
}
