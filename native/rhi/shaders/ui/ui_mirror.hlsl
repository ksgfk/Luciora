#include <core/platform.hlsli>
#include "screen.hlsli"

VK_BINDING(0, 2) Texture2D<float4> UiLayer : register(t0, space2);

[shader("vertex")]
ScreenPixel VSMain(uint vertex : SV_VertexID) { return screenVertex(vertex); }

[shader("pixel")]
float4 PSMain(ScreenPixel input) : SV_Target0 {
    return UiLayer.Load(int3(input.position.xy, 0));
}
