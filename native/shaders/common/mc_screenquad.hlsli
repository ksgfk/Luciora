#include "common/rn_target.hlsli"
RN_DECLARE_DRAW_BASES

float2 mcScreenQuad(uint vertex, out float4 position) {
    vertex = rnApplyVertexBase(vertex);
    float2 uv = float2((vertex << 1) & 2, vertex & 2);
    position = rnTargetClip(float4(uv * 2 - 1, 0, 1));
    return uv;
}
