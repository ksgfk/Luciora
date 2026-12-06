#include "common/lc_target.hlsli"
LC_DECLARE_DRAW_BASES

float2 mcScreenQuad(uint vertex, out float4 position) {
    vertex = lcApplyVertexBase(vertex);
    float2 uv = float2((vertex << 1) & 2, vertex & 2);
    position = lcTargetClip(float4(uv * 2 - 1, 0, 1));
    return uv;
}
