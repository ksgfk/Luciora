#include "common/mc_transforms.hlsli"
[[vk::binding(2, 2)]] cbuffer Fog : register(b2, space2) {
    float4 FogColor;
    float4 FogDistances;
    float FogSkyEnd;
    float FogCloudsEnd;
};
[[vk::binding(3, 2)]] Texture2D<float4> Sampler0 : register(t3, space2);
[[vk::binding(4, 2)]] SamplerState Sampler0State : register(s4, space2);

#if PHASE == TRANSMITTANCE || PHASE == ACCUMULATE
[[vk::binding(0, 1)]] Texture2D<float4> DepthBoundsSampler : register(t0, space1);
#endif
#if PHASE == ACCUMULATE
[[vk::binding(1, 1)]] Texture2D<float4> Coeff0 : register(t1, space1);
[[vk::binding(2, 1)]] Texture2D<float4> Coeff1 : register(t2, space1);
#endif

struct Pixel {
    float4 position : SV_Position;
#ifdef MC_FLAT_COLOR
    nointerpolation
#endif
    float4 color : COLOR;
    float2 uv : TEXCOORD0;
#if PHASE == FORWARD || PHASE == ACCUMULATE || defined(MC_PIXEL_FOG_DISTANCE)
    float2 fogDistance : TEXCOORD1;
#endif
};

float2 mcLightmapUV(int2 light) {
    return clamp(float2(light) / 256.0 + 0.5 / 16.0, 0.5 / 16.0, 15.5 / 16.0);
}

float linearFogValue(float distance, float start, float end) {
    if (distance <= start) return 0;
    if (distance >= end) return 1;
    return (distance - start) / (end - start);
}

float mcFogValue(float2 distances) {
    return max(linearFogValue(distances.x, FogDistances.x, FogDistances.y),
               linearFogValue(distances.y, FogDistances.z, FogDistances.w));
}

#if PHASE != FORWARD
#include "common/oit_wavelet.hlsli"
#endif

#if PHASE == TRANSMITTANCE
#define MC_PHASE_TARGET OitCoefficients
#define MC_PHASE_SEMANTIC
#else
#define MC_PHASE_TARGET float4
#define MC_PHASE_SEMANTIC : SV_Target0
#endif
MC_PHASE_TARGET mcFoggedFragment(Pixel input, float4 color) {
#if PHASE != FORWARD
    float linearDepth = ProjMat[2][3] / (input.position.z + ProjMat[2][2]);
#if PHASE == BOUNDS
    if (color.a < 0.01) discard;
    return float4(-linearDepth, linearDepth, input.position.z, color.a > 0.99 ? input.position.z : 0);
#else
    int3 pixel = int3(input.position.xy, 0);
    float depth = oitNormalizeDepth(DepthBoundsSampler.Load(pixel), linearDepth);
#if PHASE == TRANSMITTANCE
    return oitCoefficients(depth, 1 - color.a);
#else
#ifdef MC_OIT_ADDITIVE
    float visibility = oitSampleTransmittance(Coeff0.Load(pixel), Coeff1.Load(pixel), depth, 1);
    color = float4(color.rgb * color.a, 0) * visibility;
#else
    float visibility = oitSampleTransmittance(Coeff0.Load(pixel), Coeff1.Load(pixel), depth, 1 - color.a);
    color = float4(color.rgb * color.a, color.a) * visibility;
#endif
#endif
#endif
#endif
#if PHASE == FORWARD || PHASE == ACCUMULATE
#ifndef MC_UNFOGGED
    float fog = mcFogValue(input.fogDistance);
    float3 fogColor = FogColor.rgb;
#if PHASE == ACCUMULATE
    fogColor *= color.a;
#endif
    color.rgb = lerp(color.rgb, fogColor, fog * FogColor.a);
#endif
    return color;
#endif
}
