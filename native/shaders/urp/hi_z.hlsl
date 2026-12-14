#include <core/platform.hlsli>

VK_BINDING(0, 2) Texture2D<float> DepthSource : register(t0, space2);
VK_BINDING(1, 2) VK_IMAGE_FORMAT("r32f") RWTexture2D<float> DepthResult : register(u1, space2);

[shader("compute")]
[numthreads(8, 8, 1)]
void CSMain(uint3 thread : SV_DispatchThreadID) {
    uint2 p = thread.xy;
    uint2 src, dst;
    DepthResult.GetDimensions(dst.x, dst.y);
    if (any(p >= dst)) return;
    DepthSource.GetDimensions(src.x, src.y);
    // A non-power-of-two reduction includes every texel whose
    // normalized footprint overlaps this cell, even on the first, coarsened level.
    uint2 first = p * src / dst;
    uint2 last = ((p + 1) * src - 1) / dst;
#ifdef URP_OCCLUDERS
    // Any uncovered sample prevents rejection of everything projecting into this cell.
    float z = 1;
#else
    float z = 0;
#endif
    [loop]
    for (uint y = first.y; y <= last.y; ++y) {
        [loop]
        for (uint x = first.x; x <= last.x; ++x)
#ifdef URP_OCCLUDERS
            z = min(z, DepthSource.Load(int3(x, y, 0)));
#else
            z = max(z, DepthSource.Load(int3(x, y, 0)));
#endif
    }
    DepthResult[p] = z;
}
