#include <core/platform.hlsli>
#include <core/color.hlsli>
#include "common/per_view.hlsli"
#include "common/terrain_parameters.hlsli"
#include "common/mc_lighting.hlsli"
#include "common/lc_target.hlsli"
#ifdef LUCIORA_URP
#include "urp/material.hlsli"
#ifndef ALPHA_ONLY
#define URP_LEGACY
#include "urp/surface.hlsli"
#endif
#endif
VK_BINDING(0, 2) Texture2D<float4> Atlas : register(t0, space2);
VK_BINDING(1, 2) SamplerState AtlasSampler : register(s1, space2);
#ifndef ALPHA_ONLY
VK_BINDING(2, 2) Texture2D<float4> Lightmap : register(t2, space2);
#endif
struct Vertex {
    VK_LOCATION(0) float3 position : POSITION;
    VK_LOCATION(1) float4 color : COLOR;
    VK_LOCATION(2) float2 uv : TEXCOORD0;
#ifndef ALPHA_ONLY
    VK_LOCATION(3) uint2 light : TEXCOORD1;
#endif
    VK_LOCATION(4) int3 origin : TEXCOORD2;
#ifndef ALPHA_ONLY
    VK_LOCATION(5) uint fadeStart : TEXCOORD3;
#endif
};
struct Pixel {
    float4 position : SV_Position;
#ifndef ALPHA_ONLY
    VK_LOCATION(0) float sphericalDistance : TEXCOORD0;
    VK_LOCATION(1) float cylindricalDistance : TEXCOORD1;
#endif
    VK_LOCATION(2) float4 color : COLOR;
    VK_LOCATION(3) float2 uv : TEXCOORD2;
#ifndef ALPHA_ONLY
    VK_LOCATION(4) float visibility : TEXCOORD3;
#ifdef LUCIORA_URP
    VK_LOCATION(5) float3 relative : TEXCOORD4;
    VK_LOCATION(6) float2 light : TEXCOORD5;
    VK_LOCATION(7) float3 lightmap : TEXCOORD6;
#endif
#endif
};
#ifndef ALPHA_ONLY
float terrainVisibility(uint fadeStart) {
    if (fadeStart == 0u || TerrainFade.x == 0u || TerrainFade.y == 0u) return 1.0;
    uint elapsed = TerrainFade.x > fadeStart ? TerrainFade.x - fadeStart : 0u;
    return elapsed >= TerrainFade.y ? 1.0 : saturate(float(elapsed) * asfloat(TerrainFade.z));
}
#endif
Pixel terrainVertex(Vertex input) {
    Pixel output;
    float3 position = input.position + (input.origin - CameraBlock.xyz) - CameraFraction.xyz;
    output.position = lcTargetClip(mul(Proj, mul(ViewRotation, float4(position, 1))));
#ifdef ALPHA_ONLY
    output.color = input.color;
#else
    float2 lightUV = mcLightmapUV(int2(input.light));
#ifdef LUCIORA_URP
    input.color.rgb = srgb_to_linear(input.color.rgb);
#endif
    float4 lighting = Lightmap.SampleLevel(LightmapSampler, lightUV, 0);
    output.color = input.color * lighting;
#ifdef LUCIORA_URP
    output.relative = position;
    output.light = float2(input.light) / 240.0;
    output.lightmap = lighting.rgb;
    if (WorldEnvironment != 0) output.color = input.color;
#endif
    output.sphericalDistance = length(position);
    output.cylindricalDistance = max(length(position.xz), abs(position.y));
    output.visibility = lerp(1, terrainVisibility(input.fadeStart), saturate((output.sphericalDistance - 16) / 16));
#endif
    output.uv = input.uv;
    return output;
}
#include "common/mc_atlas.hlsli"
float4 terrainColor(Pixel input) {
    float4 color=mcSampleAtlas(Atlas, AtlasSampler, input.uv, AtlasSizeAndInverse.zw, TerrainFade.w != 0)*input.color;
#ifndef ALPHA_ONLY
#ifdef LUCIORA_URP
    if (WorldEnvironment != 0) {
#if defined(OIT_BOUNDS_INPUT) || SURFACE == TRANSLUCENT
        const bool translucent = true;
#else
        const bool translucent = false;
#endif
        color.rgb = urpTerrain(color.rgb, 0, urpNormal(input.relative), input.relative, input.light, input.lightmap, 1, input.visibility, translucent);
    } else
#endif
        color=lerp(WorldFogColor*float4(1,1,1,color.a),color,input.visibility);
#endif
#ifdef ALPHA_CUTOFF
    if(color.a<ALPHA_CUTOFF) discard;
#endif
    return color;
}
#ifndef ALPHA_ONLY
float4 applyFog(Pixel input,float4 color,bool premultiplied) {
#ifdef LUCIORA_URP
    if (WorldEnvironment != 0) return color;
#endif
    float fog=max(linearFogValue(input.sphericalDistance,WorldFogDistances.x,WorldFogDistances.y),
                  linearFogValue(input.cylindricalDistance,WorldFogDistances.z,WorldFogDistances.w));
    color.rgb=lerp(color.rgb,WorldFogColor.rgb*(premultiplied?color.a:1),fog*WorldFogColor.a);
    return color;
}
#endif
