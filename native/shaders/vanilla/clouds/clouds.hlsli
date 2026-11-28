#define FORWARD 0
#define BOUNDS 1
#define TRANSMITTANCE 2
#define ACCUMULATE 3
#define MC_UNFOGGED
#define MC_PIXEL_FOG_DISTANCE
#include "common/mc_fog_oit.hlsli"
[[vk::binding(5, 2)]] cbuffer CloudInfo : register(b5, space2) {
    float4 CloudColor;
    float3 CloudOffset;
    float3 CellSize;
};
#ifdef __spirv__
[[vk::image_format("r8i")]]
#endif
[[vk::binding(6, 2)]] Buffer<int> CloudFaces : register(t6, space2);
#ifndef __spirv__
cbuffer RnDrawBases : register(b1, space3) { int RnFirstVertex; uint RnFirstInstance; };
#endif

[shader("vertex")]
Pixel VSMain(uint vertex : SV_VertexID) {
#ifndef __spirv__
    vertex += uint(RnFirstVertex);
#endif
    uint face = (vertex / 4) * 3;
    int flags = CloudFaces[face + 2];
    int direction = flags & 7;
    int cellX = (CloudFaces[face] << 1) | ((flags >> 7) & 1);
    int cellZ = (CloudFaces[face + 1] << 1) | ((flags >> 6) & 1);
    uint corner = vertex % 4;
    uint bit = direction * 4 + ((flags & 16) ? 3 - corner : corner);
    float3 position = float3((0xF03CC3 >> bit) & 1, (0x6666F0 >> bit) & 1, (0xC3F066 >> bit) & 1);
    position = position * CellSize + float3(cellX, 0, cellZ) * CellSize + CloudOffset;
    static const float shades[] = {0.7, 1, 0.8, 0.8, 0.9, 0.9};
    float shade = (flags & 32) ? 1 : shades[direction];
    Pixel output = (Pixel)0;
    output.position = mcClipPosition(position);
    output.color = CloudColor * float4(shade, shade, shade, 1);
    output.fogDistance.x = length(position);
    return output;
}

[shader("pixel")]
MC_PHASE_TARGET PSMain(Pixel input) MC_PHASE_SEMANTIC {
    float4 color = input.color;
#if PHASE != BOUNDS
    color.a *= 1 - linearFogValue(input.fogDistance.x, 0, FogCloudsEnd);
#endif
    return mcFoggedFragment(input, color);
}
