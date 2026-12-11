#include "common/world_fullscreen.hlsli"
VK_BINDING(0, 1) RR_PIXEL_LOCAL(float4, Bounds, 0, LC_OIT_REGISTER(t0));

#include "common/per_view.hlsli"
#include "common/oit_composite.hlsli"

[shader("pixel")]
ScreenOutput PSMain(ScreenPixel input) {
    float4 bounds = RR_LOAD_PIXEL_LOCAL(Bounds, int3(input.position.xy, 0));
    ScreenOutput result;
    result.color = lcCullBounds(bounds, Proj);
    result.depth = bounds.a;
    return result;
}
