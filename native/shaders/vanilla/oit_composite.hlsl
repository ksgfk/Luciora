#include "common/world_fullscreen.hlsli"
VK_BINDING(0, 1) RR_PIXEL_LOCAL(float4, Bounds, 0, LC_OIT_REGISTER(t0));

#include "common/oit_composite.hlsli"
VK_BINDING(1, 1) RR_PIXEL_LOCAL(float4, Accumulation, 1, LC_OIT_REGISTER(t1));
VK_BINDING(2, 1) RR_PIXEL_LOCAL(float4, Bins1, 3, LC_OIT_REGISTER(t2));

[shader("pixel")]
ScreenOutput PSMain(ScreenPixel input) {
    int3 pixel = int3(input.position.xy, 0);
    ScreenOutput result;
    result.color = lcComposite(RR_LOAD_PIXEL_LOCAL(Accumulation, pixel), RR_LOAD_PIXEL_LOCAL(Bins1, pixel).w);
    result.depth = RR_LOAD_PIXEL_LOCAL(Bounds, pixel).b;
    return result;
}
