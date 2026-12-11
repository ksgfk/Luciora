#include <core/platform.hlsli>
#pragma radray_keyword_group GEOMETRY "IMMEDIATE" "INSTANCED"
#pragma radray_keyword_group PHASE "FORWARD" "BOUNDS" "TRANSMITTANCE" "ACCUMULATE"
#define IMMEDIATE 0
#define INSTANCED 1
#define FORWARD 0
#define BOUNDS 1
#define TRANSMITTANCE 2
#define ACCUMULATE 3

#include "common/mc_fog_oit.hlsli"
VK_BINDING(5, 2) Texture2D<float4> Sampler2 : register(t5, space2);
VK_BINDING(6, 2) SamplerState Sampler2State : register(s6, space2);

struct Vertex {
#if GEOMETRY == INSTANCED
    VK_LOCATION(0) float2 corner : TEXCOORD0;
    VK_LOCATION(1) float2 uvMask : TEXCOORD1;
    VK_LOCATION(2) float4 posScale : TEXCOORD2;
    VK_LOCATION(3) float4 rotation : TEXCOORD3;
    VK_LOCATION(4) float4 uvRect : TEXCOORD4;
    VK_LOCATION(5) float4 color : TEXCOORD5;
#if PHASE == FORWARD || PHASE == ACCUMULATE
    VK_LOCATION(6) int2 light : TEXCOORD6;
#endif
#else
    VK_LOCATION(0) float3 position : TEXCOORD0;
    VK_LOCATION(1) float2 uv : TEXCOORD1;
    VK_LOCATION(2) float4 color : TEXCOORD2;
#if PHASE == FORWARD || PHASE == ACCUMULATE
    VK_LOCATION(3) int2 light : TEXCOORD3;
#endif
#endif
};

float3 rotateCorner(float2 corner, float4 q) {
    float4 square = q * q;
    float3 axisX = float3(square.x - square.y - square.z + square.w,
                          2 * (q.x * q.y + q.z * q.w), 2 * (q.x * q.z - q.y * q.w));
    float3 axisY = float3(2 * (q.x * q.y - q.z * q.w),
                          square.y - square.x - square.z + square.w, 2 * (q.y * q.z + q.x * q.w));
    return (axisX * corner.x + axisY * corner.y) / dot(q, q);
}

[shader("vertex")]
Pixel VSMain(Vertex input) {
    Pixel pixel;
#if GEOMETRY == INSTANCED
    float3 position = rotateCorner(input.corner, input.rotation) * input.posScale.w + input.posScale.xyz;
    pixel.uv = float2(input.uvMask.x > 0.5 ? input.uvRect.y : input.uvRect.x, input.uvMask.y > 0.5 ? input.uvRect.w : input.uvRect.z);
    float4 color = mcWorldColor(input.color.bgra);
#else
    float3 position = input.position;
    pixel.uv = input.uv;
    float4 color = mcWorldColor(input.color);
#endif
    pixel.position = mcClipPosition(position);
    pixel.color = color;
#if PHASE == FORWARD || PHASE == ACCUMULATE
    pixel.color *= Sampler2.SampleLevel(Sampler2State, mcLightmapUV(input.light), 0);
    pixel.fogDistance = float2(length(position), max(length(position.xz), abs(position.y)));
#endif
    return pixel;
}

[shader("pixel")]
MC_PHASE_TARGET PSMain(Pixel input) MC_PHASE_SEMANTIC {
    float4 color = Sampler0.Sample(Sampler0State, input.uv) * input.color * ColorModulator;
    if (color.a < 0.1) discard;
    return mcFoggedFragment(input, color);
}
