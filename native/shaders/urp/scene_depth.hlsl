#include <core/platform.hlsli>
#include "screen.hlsli"

VK_BINDING(0, 2) Texture2DArray<float> SceneDepth : register(t0, space2);
struct DepthParameters { float2 scale; float2 lastPixel; };
VK_PUSH_CONSTANT ConstantBuffer<DepthParameters> Transfer : register(b0);

[shader("vertex")]
ScreenPixel VSMain(uint vertex : SV_VertexID) { return screenVertex(vertex); }

[shader("pixel")]
float PSMain(ScreenPixel input) : SV_Depth {
    int2 pixel = int2(min(input.position.xy * Transfer.scale, Transfer.lastPixel));
    return SceneDepth.Load(int4(pixel, 0, 0));
}
