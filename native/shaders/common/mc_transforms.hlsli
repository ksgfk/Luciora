#include <core/platform.hlsli>
#include "common/lc_target.hlsli"
VK_BINDING(0, 2) cbuffer Projection : register(b0, space2) {
    column_major float4x4 ProjMat;
};
VK_BINDING(1, 2) cbuffer DynamicTransforms : register(b1, space2) {
    column_major float4x4 ModelViewMat;
    column_major float4x4 TextureMat;
    float4 ColorModulator;
    float3 ModelOffset;
};

float4 mcRawClipPosition(float3 position) {
    return mul(ProjMat, mul(ModelViewMat, float4(position, 1)));
}

float4 mcClipPosition(float3 position) {
    return lcTargetClip(mcRawClipPosition(position));
}
