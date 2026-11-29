#include <core/platform.hlsli>
#include "frame.hlsli"
#include "common/mc_lighting.hlsli"
#include "common/mc_terrain_transform.hlsli"
VK_BINDING(0, 2) Texture2D<float4> Atlas : register(t0, space2);
VK_BINDING(1, 2) SamplerState AtlasSampler : register(s1, space2);
#ifndef ALPHA_ONLY
VK_BINDING(2, 2) Texture2D<float4> Lightmap : register(t2, space2);
VK_BINDING(3, 2) SamplerState LightSampler : register(s3, space2);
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
#ifndef __spirv__
    float4 viewPosition = mcTerrainMultiply(transpose(View), float4(position, 1));
    output.position = mcTerrainMultiply(transpose(Projection), viewPosition);
    output.position.y *= CameraFraction.w;
#else
    output.position = mul(float4(position, 1), mul(transpose(View), transpose(Projection)));
#endif
#ifdef ALPHA_ONLY
    output.color = input.color;
#else
    float2 lightUV = mcLightmapUV(int2(input.light));
    output.color = input.color * Lightmap.SampleLevel(LightSampler, lightUV, 0);
    output.sphericalDistance = length(position);
    output.cylindricalDistance = max(length(position.xz), abs(position.y));
    output.visibility = lerp(1, terrainVisibility(input.fadeStart), saturate((output.sphericalDistance - 16) / 16));
#endif
    output.uv = input.uv;
    return output;
}
#include "common/mc_atlas.hlsli"
float4 terrainColor(Pixel input) {
    float4 color=mcSampleAtlas(Atlas, AtlasSampler, input.uv, AtlasSizeAndInverse.zw, CameraBlock.w != 0)*input.color;
#ifndef ALPHA_ONLY
    color=lerp(FogColor*float4(1,1,1,color.a),color,input.visibility);
#endif
#ifdef ALPHA_CUTOFF
    if(color.a<ALPHA_CUTOFF) discard;
#endif
    return color;
}
#ifndef ALPHA_ONLY
float4 applyFog(Pixel input,float4 color,bool premultiplied) {
    float fog=max(linearFogValue(input.sphericalDistance,FogDistances.x,FogDistances.y),
                  linearFogValue(input.cylindricalDistance,FogDistances.z,FogDistances.w));
    color.rgb=lerp(color.rgb,FogColor.rgb*(premultiplied?color.a:1),fog*FogColor.a);
    return color;
}
#endif
