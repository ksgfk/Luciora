#ifndef LUCIORA_URP_FOG_DEPTH
#define LUCIORA_URP_FOG_DEPTH
#include "urp/froxel.hlsli"

// Only a farthest-depth hierarchy can prove that all four neighbours
// of a linearly sampled shaft terminate in front of a slice.
float urpFogDepth(Texture2D<float> depths, uint2 cell) {
    uint2 size;
    depths.GetDimensions(size.x, size.y);
    uint2 grid = 2 * URP_FOG_GRID.xy;
    uint2 first = uint2(max(0, 2 * int2(cell) - 1)) * size / grid;
    uint2 last = (min(grid, 2 * cell + 3) * size - 1) / grid;
    float z = 1;
    [loop]
    for (uint y = first.y; y <= last.y; ++y) {
        [loop]
        for (uint x = first.x; x <= last.x; ++x) {
            z = min(z, depths.Load(int3(x, y, 0)));
            if (z == 0) return 0;
        }
    }
    return z;
}

uint urpFogSlices(float z, uint2 cell) {
    if (z <= 0 || InvViewProj[3].z <= 0) return URP_FOG_GRID.z;
    float2 span = 2.0 / URP_FOG_GRID.xy;
    float4 h = mul(InvViewProj, float4((cell + .5) * span - 1, z, 1));
    // Bound clip.w over the footprint, including oblique projections.
    float inverseW = h.w - dot(abs(InvViewProj[3].xy), span);
    if (inverseW <= 0) return URP_FOG_GRID.z;
    if (WorldMedium == 0 && WorldFogDistances.w > 0) {
        // The horizon fade blends in the full sky path beyond the terrain.
        float3 margin = abs(mul(InvViewProj, float4(span.x, 0, 0, 0)).xyz)
                      + abs(mul(InvViewProj, float4(0, span.y, 0, 0)).xyz);
        if (length(abs(h.xyz) + margin) >= .74 * WorldFogDistances.w * inverseW)
            return URP_FOG_GRID.z;
    }
    return min(URP_FOG_GRID.z, 1u + uint(ceil(urpFogCoordinate(rcp(inverseW)))));
}
#endif
