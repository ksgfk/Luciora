#include "common/world_fullscreen.hlsli"
VK_BINDING(0, 1) Texture2D<float> GizmoDepth : register(t0, space1);

[shader("pixel")]
float PSMain(ScreenPixel input) : SV_Depth {
    float depth = GizmoDepth.Load(int3(input.position.xy, 0));
    if (depth == 0) discard;
    return depth;
}
