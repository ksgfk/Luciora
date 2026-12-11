#include <core/pixel_local.hlsli>
#define LC_INPUT_REGISTER(reg) reg, space1
#include "common/oit_bins.hlsli"

float deviceToLinearDepth(float depth) { return Proj[2][3]/(depth+Proj[2][2]); }
#ifdef OIT_BOUNDS_INPUT
VK_BINDING(0, 1) RR_PIXEL_LOCAL(float4, DepthBounds, 0, LC_INPUT_REGISTER(t0));
float normalizeDepth(int2 pos, float deviceDepth) {
    return oitNormalizeDepth(RR_LOAD_PIXEL_LOCAL(DepthBounds, int3(pos, 0)), deviceToLinearDepth(deviceDepth));
}
#endif
#ifdef OIT_COEFFICIENT_INPUT
VK_BINDING(1, 1) RR_PIXEL_LOCAL(float4, Coeff0, 2, LC_INPUT_REGISTER(t1));
VK_BINDING(2, 1) RR_PIXEL_LOCAL(float4, Coeff1, 3, LC_INPUT_REGISTER(t2));
float sampleTransmittance(int2 pos, float originalDepth, float currentTransmittance) {
    return oitSampleTransmittance(RR_LOAD_PIXEL_LOCAL(Coeff0, int3(pos, 0)), RR_LOAD_PIXEL_LOCAL(Coeff1, int3(pos, 0)), originalDepth, currentTransmittance);
}
#endif

#undef LC_INPUT_REGISTER
