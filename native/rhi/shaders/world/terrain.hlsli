#include <core/platform.hlsli>

VK_BINDING(0, 0) cbuffer View : register(b0, space0) {
    float4x4 Projection;
    float4x4 Rotation;
    int3 CameraBlock;
    float Cutoff;
    float3 CameraFraction;
    float Padding;
    float4 FogColor;
    float4 FogDistances;
    float2 Pixel;
    float2 Shrink;
};
#if INDEXED_PAGES
VK_BINDING(0, 1) ByteAddressBuffer Pages[24] : register(t0, space1);
#else
VK_BINDING(0, 1) ByteAddressBuffer Heap : register(t0, space1);
#endif
#if !DEPTH_PASS
VK_BINDING(1, 0) Texture2D<float4> Atlas : register(t1, space0);
VK_BINDING(2, 0) SamplerState AtlasSampler : register(s2, space0);
VK_BINDING(3, 0) Texture2D<float4> Lightmap : register(t3, space0);
VK_BINDING(4, 0) SamplerState LightSampler : register(s4, space0);
#endif

struct Vertex {
    float4 position : SV_Position;
#if !DEPTH_PASS
    VK_LOCATION(0) float4 color : TEXCOORD0;
    VK_LOCATION(1) float2 uv : TEXCOORD1;
    VK_LOCATION(2) float2 distance : TEXCOORD2;
    VK_LOCATION(3) float visibility : TEXCOORD3;
#endif
};

uint4 bytesOf(uint word) {
    return (word >> uint4(0, 8, 16, 24)) & 255u;
}
