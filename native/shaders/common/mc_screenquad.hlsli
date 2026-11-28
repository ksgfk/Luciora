#ifndef __spirv__
cbuffer RnDrawBases : register(b1, space3) { int RnFirstVertex; uint RnFirstInstance; };
#endif

float2 mcScreenQuad(uint vertex, out float4 position) {
#ifndef __spirv__
    vertex += uint(RnFirstVertex);
#endif
    float2 uv = float2((vertex << 1) & 2, vertex & 2);
    position = float4(uv * 2 - 1, 0, 1);
#ifndef __spirv__
    position.y = -position.y;
#endif
    return uv;
}
