#define FORWARD 0
#define BOUNDS 1
#define TRANSMITTANCE 2
#define ACCUMULATE 3
#define LINE 0
#define POINT 1
#if STROKE == POINT
#define MC_UNFOGGED
#endif
#include "common/mc_fog_oit.hlsli"
[[vk::binding(5, 2)]] cbuffer Globals : register(b5, space2) { float2 ScreenSize : packoffset(c2); };
#ifndef __spirv__
cbuffer RnDrawBases : register(b1, space3) { int RnFirstVertex; uint RnFirstInstance; };
#endif
struct StrokeVertex {
    float3 position : TEXCOORD0;
    float4 color : TEXCOORD1;
    float width : TEXCOORD2;
#if STROKE == LINE
    float3 normal : TEXCOORD3;
#endif
};

#if STROKE == LINE
float4 lineClip(float3 position) {
    float4 view = mul(ModelViewMat, float4(position, 1));
    view.xyz *= 1 - 1.0 / 256;
    return mul(ProjMat, view);
}
#endif

[shader("vertex")]
Pixel VSMain(StrokeVertex input, uint vertex : SV_VertexID) {
#ifndef __spirv__
    vertex += uint(RnFirstVertex);
#endif
    Pixel output = (Pixel)0;
#if STROKE == POINT
    static const float2 corners[6] = {float2(-1,-1), float2(1,-1), float2(1,1), float2(1,1), float2(-1,1), float2(-1,-1)};
    output.position = mul(ProjMat, mul(ModelViewMat, float4(input.position, 1)));
    output.position.xy += corners[vertex % 6] * input.width / ScreenSize * output.position.w;
#else
    float4 start = lineClip(input.position), end = lineClip(input.position + input.normal);
    float2 direction = normalize((end.xy / end.w - start.xy / start.w) * ScreenSize);
    float2 offset = float2(-direction.y, direction.x) * input.width / ScreenSize;
    if (offset.x < 0) offset = -offset;
    float3 ndc = start.xyz / start.w;
    ndc.xy += (vertex & 1) ? -offset : offset;
    output.position = float4(ndc * start.w, start.w);
#if PHASE == FORWARD || PHASE == ACCUMULATE
    output.fogDistance = float2(length(input.position), max(length(input.position.xz), abs(input.position.y)));
#endif
#endif
#ifndef __spirv__
    output.position.y = -output.position.y;
#endif
    output.color = input.color;
    return output;
}

[shader("pixel")]
MC_PHASE_TARGET PSMain(Pixel input) MC_PHASE_SEMANTIC {
#if STROKE == POINT
    if (input.color.a == 0) discard;
#endif
    return mcFoggedFragment(input, input.color * ColorModulator);
}
