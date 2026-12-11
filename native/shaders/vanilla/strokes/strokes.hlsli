#include <core/platform.hlsli>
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
#if STROKE == LINE
VK_BINDING(5, 2) cbuffer Globals : register(b5, space2) { float2 ScreenSize : packoffset(c2); };
#endif
#if STROKE == POINT
LC_DECLARE_POINT_PARAMS
VK_BINDING(2, 3) Buffer<uint> LcPointIndices : register(t2, space3);
VK_BINDING(3, 3) Buffer<uint> LcPointVertex0 : register(t3, space3);
#else
LC_DECLARE_STROKE_BASE
#endif
struct StrokeVertex {
    VK_LOCATION(0) float3 position : TEXCOORD0;
    VK_LOCATION(1) float4 color : TEXCOORD1;
    VK_LOCATION(2) float width : TEXCOORD2;
#if STROKE == LINE
    VK_LOCATION(3) float3 normal : TEXCOORD3;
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
Pixel VSMain(
#if STROKE == LINE
    StrokeVertex input,
#endif
    uint vertex : SV_VertexID) {
#if STROKE == POINT
    uint pointIndex = vertex / 6;
    uint address = lcParams[1].x + pointIndex * lcParams[1].y;
    if (lcParams[1].y == 2) pointIndex = (LcPointIndices[address >> 2] >> ((address & 2u) * 8)) & 65535u;
    else if (lcParams[1].y == 4) pointIndex = LcPointIndices[address >> 2];
    uint offset = lcParams[2].x + (pointIndex + lcParams[0].x) * 20;
    StrokeVertex input;
    offset >>= 2;
    input.position = asfloat(uint3(LcPointVertex0[offset], LcPointVertex0[offset + 1], LcPointVertex0[offset + 2]));
    uint rgba = LcPointVertex0[offset + 3];
    input.color = float4((rgba >> uint4(0,8,16,24)) & 255) / 255.0;
    input.width = asfloat(LcPointVertex0[offset + 4]);
#else
    vertex = lcStrokeVertex(vertex);
#endif
    Pixel output = (Pixel)0;
#if STROKE == POINT
    static const float2 corners[6] = {float2(-1,-1), float2(1,-1), float2(1,1), float2(1,1), float2(-1,1), float2(-1,-1)};
    output.position = mul(ProjMat, mul(ModelViewMat, float4(input.position, 1)));
    output.position.xy += corners[vertex % 6] * max(input.width, 0) * asfloat(lcParams[0].zw) * output.position.w;
#else
    float4 start = lineClip(input.position), end = lineClip(input.position + input.normal);
    float2 ndc = start.xy / start.w;
    float2 direction = normalize((end.xy / end.w - ndc) * ScreenSize);
    float2 offset = float2(-direction.y, direction.x) * input.width / ScreenSize;
    if (offset.x < 0) offset = -offset;
    ndc += (vertex & 1) ? -offset : offset;
    output.position = float4(ndc * start.w, start.zw);
#if PHASE == FORWARD || PHASE == ACCUMULATE
    output.fogDistance = float2(length(input.position), max(length(input.position.xz), abs(input.position.y)));
#endif
#endif
    output.position = lcTargetClip(output.position);
    output.color = mcWorldColor(input.color);
    return output;
}

[shader("pixel")]
MC_PHASE_TARGET PSMain(Pixel input) MC_PHASE_SEMANTIC {
#if STROKE == POINT
    if (input.color.a == 0) discard;
#endif
    return mcFoggedFragment(input, input.color * ColorModulator);
}
