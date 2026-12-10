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

struct Vertex {
#if GEOMETRY == INSTANCED
    VK_LOCATION(0) float3 local : TEXCOORD0;
    VK_LOCATION(1) float4 originU0 : TEXCOORD1;
    VK_LOCATION(2) float4 edgeXU1 : TEXCOORD2;
    VK_LOCATION(3) float4 edgeZV0 : TEXCOORD3;
    VK_LOCATION(4) float v1 : TEXCOORD4;
    VK_LOCATION(5) float4 color : TEXCOORD5;
#else
    VK_LOCATION(0) float3 position : TEXCOORD0;
    VK_LOCATION(1) float4 color : TEXCOORD1;
    VK_LOCATION(2) float2 uv : TEXCOORD2;
#endif
};

[shader("vertex")]
Pixel VSMain(Vertex input) {
    Pixel output;
#if GEOMETRY == INSTANCED
    float3 position = input.originU0.xyz + input.local.x * input.edgeXU1.xyz + input.local.z * input.edgeZV0.xyz;
    output.uv = float2(input.local.x > 0.5 ? input.edgeXU1.w : input.originU0.w,
                       input.local.z > 0.5 ? input.v1 : input.edgeZV0.w);
#else
    float3 position = input.position;
    output.uv = input.uv;
#endif
    output.position = mcClipPosition(position);
    output.color = mcWorldColor(input.color);
#if PHASE == FORWARD || PHASE == ACCUMULATE
    output.fogDistance = float2(length(position), max(length(position.xz), abs(position.y)));
#endif
    return output;
}

[shader("pixel")]
MC_PHASE_TARGET PSMain(Pixel input) MC_PHASE_SEMANTIC {
    float4 color = Sampler0.Sample(Sampler0State, saturate(input.uv)) * (input.color * ColorModulator);
    return mcFoggedFragment(input, color);
}
