#include <core/platform.hlsli>
#include "common/mc_transforms.hlsli"
VK_BINDING(2, 2) cbuffer Fog : register(b2, space2) {
    float4 FogColor;
    float4 FogDistances;
    float FogSkyEnd;
    float FogCloudsEnd;
};
#ifdef LUCIORA_LINEAR_WORLD
#include <core/color.hlsli>
float4 mcWorldColor(float4 encoded) { return float4(srgb_to_linear(encoded.rgb), encoded.a); }
#define FogColor mcWorldColor(FogColor)
#define ColorModulator mcWorldColor(ColorModulator)
#else
#define mcWorldColor(value) (value)
#endif
VK_BINDING(3, 2) Texture2D<float4> Sampler0 : register(t3, space2);
VK_BINDING(4, 2) SamplerState Sampler0State : register(s4, space2);

#if PHASE == TRANSMITTANCE || PHASE == ACCUMULATE
VK_BINDING(0, 1) Texture2D<float4> DepthBoundsSampler : register(t0, space1);
#endif
#if PHASE == ACCUMULATE
VK_BINDING(1, 1) Texture2D<float4> Bins0 : register(t1, space1);
VK_BINDING(2, 1) Texture2D<float4> Bins1 : register(t2, space1);
#endif

struct Pixel {
    float4 position : SV_Position;
    VK_LOCATION(0)
#ifdef MC_FLAT_COLOR
    nointerpolation
#endif
    float4 color : COLOR;
    VK_LOCATION(1) float2 uv : TEXCOORD0;
#if PHASE == FORWARD || PHASE == ACCUMULATE || defined(MC_PIXEL_FOG_DISTANCE)
    VK_LOCATION(2) float2 fogDistance : TEXCOORD1;
#endif
};

#include "common/mc_lighting.hlsli"

float mcFogValue(float2 distances) {
    return max(linearFogValue(distances.x, FogDistances.x, FogDistances.y),
               linearFogValue(distances.y, FogDistances.z, FogDistances.w));
}

#if PHASE != FORWARD
#include "common/oit_bins.hlsli"
#endif

#if PHASE == TRANSMITTANCE
#define MC_PHASE_TARGET OitBins
#define MC_PHASE_SEMANTIC
#else
#define MC_PHASE_TARGET float4
#define MC_PHASE_SEMANTIC : SV_Target0
#endif
MC_PHASE_TARGET mcFoggedFragment(Pixel input, float4 color) {
#if (PHASE == FORWARD || PHASE == ACCUMULATE) && !defined(MC_UNFOGGED)
    color.rgb = lerp(color.rgb, FogColor.rgb, mcFogValue(input.fogDistance) * FogColor.a);
#endif
#if PHASE != FORWARD
    float linearDepth = ProjMat[2][3] / (input.position.z + ProjMat[2][2]);
#if PHASE == BOUNDS
    if (color.a < 0.01) discard;
    return float4(-linearDepth, linearDepth, input.position.z, color.a > 0.99 ? input.position.z : 0);
#else
    int3 pixel = int3(input.position.xy, 0);
    float depth = oitNormalizeDepth(DepthBoundsSampler.Load(pixel), linearDepth);
#if PHASE == TRANSMITTANCE
    return oitBins(depth, 1 - color.a);
#else
#ifdef MC_OIT_ADDITIVE
    float visibility = oitSampleTransmittance(Bins0.Load(pixel), Bins1.Load(pixel), depth, 1);
    color = float4(color.rgb * color.a, 0) * visibility;
#else
    float visibility = oitSampleTransmittance(Bins0.Load(pixel), Bins1.Load(pixel), depth, 1 - color.a);
    color = float4(color.rgb * color.a, color.a) * visibility;
#endif
#endif
#endif
#endif
#if PHASE == FORWARD || PHASE == ACCUMULATE
    return color;
#endif
}
