#include <core/pixel_local.hlsli>
#define LC_INPUT_REGISTER(reg) reg, space1
#include "common/mc_transforms.hlsli"
#ifdef LUCIORA_URP
#include "urp/atmosphere.hlsli"
#define FogColor WorldFogColor
#define FogDistances WorldFogDistances
#define FogSkyEnd WorldSkyFogEnd
#define FogCloudsEnd WorldCloudFogEnd
#else
VK_BINDING(2, 2) cbuffer Fog : register(b2, space2) {
    float4 FogColor;
    float4 FogDistances;
    float FogSkyEnd;
    float FogCloudsEnd;
};
#endif
VK_BINDING(3, 2) Texture2D<float4> Sampler0 : register(t3, space2);
VK_BINDING(4, 2) SamplerState Sampler0State : register(s4, space2);

#if PHASE == TRANSMITTANCE || PHASE == ACCUMULATE
VK_BINDING(0, 1) RR_PIXEL_LOCAL(float4, DepthBoundsSampler, 0, LC_INPUT_REGISTER(t0));
#endif
#if PHASE == ACCUMULATE
VK_BINDING(1, 1) RR_PIXEL_LOCAL(float4, Bins0, 2, LC_INPUT_REGISTER(t1));
VK_BINDING(2, 1) RR_PIXEL_LOCAL(float4, Bins1, 3, LC_INPUT_REGISTER(t2));
#endif

struct Pixel {
#ifdef LC_RELIEF_DEPTH
    noperspective centroid
#endif
    float4 position : SV_Position;
    VK_LOCATION(0)
#ifdef MC_FLAT_COLOR
    nointerpolation
#endif
    float4 color : COLOR;
    VK_LOCATION(1) float2 uv : TEXCOORD0;
#ifdef LC_PARTICLE
    VK_LOCATION(3) nointerpolation float3 particle : TEXCOORD2;
#elif defined(URP_WEATHER)
    VK_LOCATION(3) nointerpolation float2 weather : TEXCOORD2;
#endif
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
#ifdef LUCIORA_URP
    if (WorldEnvironment != 0) {
        if (!(WorldFlags & LC_WORLD_HAND) || WorldMedium == 1)
            color.rgb = urpAerial(color.rgb, urpPosition(input.position.xyz), 1);
    } else
#endif
        color.rgb = lerp(color.rgb, FogColor.rgb, mcFogValue(input.fogDistance) * FogColor.a);
#endif
#if PHASE != FORWARD
    float linearDepth = ProjMat[2][3] / (input.position.z + ProjMat[2][2]);
#if PHASE == BOUNDS
    if (color.a < 0.01) discard;
    return float4(-linearDepth, linearDepth, input.position.z, color.a > 0.99 ? input.position.z : 0);
#else
    int3 pixel = int3(input.position.xy, 0);
    float depth = oitNormalizeDepth(RR_LOAD_PIXEL_LOCAL(DepthBoundsSampler, pixel), linearDepth);
#if PHASE == TRANSMITTANCE
    return oitBins(depth, 1 - color.a);
#else
#ifdef MC_OIT_ADDITIVE
    float visibility = oitSampleTransmittance(RR_LOAD_PIXEL_LOCAL(Bins0, pixel), RR_LOAD_PIXEL_LOCAL(Bins1, pixel), depth, 1);
    color = float4(color.rgb * color.a, 0) * visibility;
#else
    float visibility = oitSampleTransmittance(RR_LOAD_PIXEL_LOCAL(Bins0, pixel), RR_LOAD_PIXEL_LOCAL(Bins1, pixel), depth, 1 - color.a);
    color = float4(color.rgb * color.a, color.a) * visibility;
#endif
#endif
#endif
#endif
#if PHASE == FORWARD || PHASE == ACCUMULATE
    return color;
#endif
}

#undef LC_INPUT_REGISTER
