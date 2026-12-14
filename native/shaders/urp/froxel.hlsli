#ifndef LUCIORA_URP_FROXEL
#define LUCIORA_URP_FROXEL
#include "common/per_view.hlsli"

// The foveal path is integrated in the froxel prefix. The lens adds the
// extra peripheral path and also covers configurations without froxels.
float urpSightExtinction() {
    float adaptation = Darkness * (.72 + .28 * cos(WorldSeconds * 6.28318530718 * (465.0 / 1024)));
    return adaptation * .095 + Blindness * .36;
}

// 64 logarithmic intervals cover the near field and the first 256 blocks.
static const uint3 URP_FOG_GRID = uint3(160, 90, 64);
float urpFogBoundary(float slice) {
    return .125 * (exp2(slice * (11.0 / 64)) - 1);
}
float urpFogCoordinate(float z) {
    return log2(1 + 8 * max(z, 0)) * (64.0 / 11);
}
// The inclusive scan is tiled for bilinear fetches in both OIT and forward variants.
uint2 urpFogOrigin(uint z) {
    return uint2(z & 7, z >> 3) * URP_FOG_GRID.xy;
}
#endif
