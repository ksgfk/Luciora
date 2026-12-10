#include <core/platform.hlsli>
#include "screen.hlsli"

VK_BINDING(0, 2) Texture2DArray<float4> SceneColor : register(t0, space2);

[shader("vertex")]
ScreenPixel VSMain(uint vertex : SV_VertexID) {
    return screenVertex(vertex);
}

[shader("pixel")]
float4 PSMain(ScreenPixel input) : SV_Target0 {
    return SceneColor.Load(int4(int2(input.position.xy), 0, 0));
}
