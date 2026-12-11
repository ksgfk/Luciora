#include "common/world_fullscreen.hlsli"
VK_BINDING(0, 1) RR_PIXEL_LOCAL(float4, Bounds, 0, LC_OIT_REGISTER(t0));

[shader("pixel")]
float4 PSMain(ScreenPixel input) : SV_Target0 {
    return RR_LOAD_PIXEL_LOCAL(Bounds, int3(input.position.xy, 0));
}
