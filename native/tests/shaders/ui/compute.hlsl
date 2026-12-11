#include <core/platform.hlsli>

struct OffsetData { float4 value; };
VK_PUSH_CONSTANT ConstantBuffer<OffsetData> Offset : register(b0);
VK_BINDING(0, 2) Texture2D<float4> Surface : register(t0, space2);
VK_BINDING(1, 2) SamplerState PointClamp : register(s1, space2);
VK_BINDING(2, 2) Texture2D<float4> Color : register(t2, space2);
VK_BINDING(3, 2) VK_IMAGE_FORMAT("rgba32f") RWTexture2D<float4> Output : register(u3, space2);

[shader("compute")]
[numthreads(2, 2, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    Output[id.xy] = Surface.SampleLevel(PointClamp, float2(0.5, 0.5), 0) + Color[id.xy] + Offset.value;
}
