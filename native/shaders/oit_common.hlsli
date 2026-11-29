#include <core/platform.hlsli>
#include "common/oit_wavelet.hlsli"

float deviceToLinearDepth(float depth) { return Projection[2][3]/(depth+Projection[2][2]); }
#ifdef OIT_BOUNDS_INPUT
VK_BINDING(0, 1) Texture2D<float4> DepthBounds : register(t0, space1);
float normalizeDepth(int2 pos, float deviceDepth) {
    return oitNormalizeDepth(DepthBounds.Load(int3(pos, 0)), deviceToLinearDepth(deviceDepth));
}
#endif
#ifdef OIT_COEFFICIENT_INPUT
VK_BINDING(1, 1) Texture2D<float4> Coeff0 : register(t1, space1);
VK_BINDING(2, 1) Texture2D<float4> Coeff1 : register(t2, space1);
float sampleTransmittance(int2 pos, float originalDepth, float currentTransmittance) {
    return oitSampleTransmittance(Coeff0.Load(int3(pos, 0)), Coeff1.Load(int3(pos, 0)), originalDepth, currentTransmittance);
}
#endif
