#include <core/platform.hlsli>
#include "screen.hlsli"

VK_BINDING(0, 2) Texture2D<float4> SceneColor : register(t0, space2);
VK_BINDING(1, 2) cbuffer OutputParameters : register(b1, space2) {
    int4 OutputRegion;
    int4 OutputSizes;
};

[shader("vertex")]
ScreenPixel VSMain(uint vertex : SV_VertexID) {
    return screenVertex(vertex);
}

[shader("pixel")]
float4 PSMain(ScreenPixel input) : SV_Target0 {
    int2 pixel = int2(input.position.xy);
    int2 src = pixel * OutputSizes.xy / OutputSizes.zw;
    if (OutputRegion.x > 0) src.y = OutputSizes.y - 1 - src.y;
    float4 color = SceneColor.Load(int3(src, 0));
    color.b = (pixel.x == OutputSizes.z - 1) ? 1.0 : 0.0;
    return color;
}
