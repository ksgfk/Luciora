#include <core/platform.hlsli>
#pragma radray_keyword_group OPERATION "BLIT_COLOR" "BLIT_DEPTH" "INTEGRATE_DEPTH" "CULL_BOUNDS" "COMPOSITE"
#define BLIT_COLOR 0
#define BLIT_DEPTH 1
#define INTEGRATE_DEPTH 2
#define CULL_BOUNDS 3
#define COMPOSITE 4
#include "common/mc_screenquad.hlsli"
#if OPERATION == COMPOSITE
#include "common/oit_wavelet.hlsli"
#endif

VK_BINDING(0, 1) Texture2D<float4> InSampler : register(t0, space1);
VK_BINDING(1, 1) SamplerState InSamplerState : register(s1, space1);
VK_BINDING(2, 1) Texture2D<float4> DepthBoundsSampler : register(t2, space1);
VK_BINDING(3, 1) Texture2D<float4> Sampler0 : register(t3, space1);
VK_BINDING(4, 1) Texture2D<float4> Coeff0 : register(t4, space1);
VK_BINDING(5, 1) Texture2D<float4> Coeff1 : register(t5, space1);
VK_BINDING(0, 2) cbuffer Projection : register(b0, space2) { column_major float4x4 ProjMat; };

struct ScreenPixel { float4 position : SV_Position; VK_LOCATION(0) float2 uv : TEXCOORD0; };
[shader("vertex")]
ScreenPixel VSMain(uint vertex : SV_VertexID) {
    ScreenPixel output;
    output.uv = mcScreenQuad(vertex, output.position);
    return output;
}

struct ScreenResult {
#if OPERATION != BLIT_DEPTH && OPERATION != INTEGRATE_DEPTH
    float4 color : SV_Target0;
#endif
#if OPERATION != BLIT_COLOR
    float depth : SV_Depth;
#endif
};
[shader("pixel")]
ScreenResult PSMain(ScreenPixel input) {
    ScreenResult output;
#if OPERATION == BLIT_COLOR
    output.color = InSampler.Sample(InSamplerState, input.uv);
#elif OPERATION == BLIT_DEPTH
    output.depth = InSampler.Sample(InSamplerState, input.uv).r;
#elif OPERATION == INTEGRATE_DEPTH
    output.depth = InSampler.Load(int3(input.position.xy, 0)).r;
    if (output.depth == 0) discard;
#else
    int3 pixel = int3(input.position.xy, 0);
    float4 bounds = DepthBoundsSampler.Load(pixel);
#if OPERATION == CULL_BOUNDS
    float opaqueDepth = ProjMat[2][3] / (bounds.a + ProjMat[2][2]);
    output.color = float4(bounds.r, min(bounds.g, opaqueDepth), bounds.ba);
    output.depth = bounds.a;
#else
    float4 accumulated = Sampler0.Load(pixel);
    float transmittance = oitSampleTransmittance(Coeff0.Load(pixel), Coeff1.Load(pixel), 100000, 1);
    float coverage = 1 - (transmittance < 0.02 ? 0 : transmittance);
    if (coverage < 0.00001 && dot(accumulated.rgb, float3(1, 1, 1)) < 0.00001) discard;
    float normalization = accumulated.a > 0.00001 ? coverage / accumulated.a : 1;
    output.color = float4(accumulated.rgb * normalization, coverage);
    output.depth = bounds.b;
#endif
#endif
    return output;
}
