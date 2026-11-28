#include "screen.hlsli"

[[vk::binding(0, 2)]] Texture2D<float4> SceneColor : register(t0, space2);
[[vk::binding(1, 2)]] cbuffer OutputParameters : register(b1, space2) {
    int4 OutputRegion;
};

[shader("vertex")]
ScreenPixel VSMain(uint vertex : SV_VertexID) {
    return screenVertex(vertex);
}

[shader("pixel")]
float4 PSMain(ScreenPixel input) : SV_Target0 {
    int2 pixel = int2(input.position.xy);
    if (OutputRegion.x > 0) pixel.y = OutputRegion.x - 1 - pixel.y;
    return SceneColor.Load(int3(pixel, 0));
}
