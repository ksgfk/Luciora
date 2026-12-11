#include <core/platform.hlsli>
#include "common/lc_target.hlsli"
#ifdef LUCIORA_URP
#include "common/per_view.hlsli"
#include <core/color.hlsli>
#define ProjMat Proj
float4 mcWorldColor(float4 encoded) { return float4(srgb_to_linear(encoded.rgb), encoded.a); }
#else
#define mcWorldColor(value) (value)
VK_BINDING(0, 2) cbuffer Projection : register(b0, space2) {
    column_major float4x4 ProjMat;
};
#endif
VK_BINDING(1, 2) cbuffer DynamicTransforms : register(b1, space2) {
    column_major float4x4 ModelViewMat;
    column_major float4x4 TextureMat;
    float4 ColorModulator;
    float3 ModelOffset;
};

#ifdef LUCIORA_URP
#define ColorModulator mcWorldColor(ColorModulator)
#endif

float4 mcRawClipPosition(float3 position) {
    return mul(ProjMat, mul(ModelViewMat, float4(position, 1)));
}

float4 mcClipPosition(float3 position) {
    return lcTargetClip(mcRawClipPosition(position));
}
