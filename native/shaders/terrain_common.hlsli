#include "frame.hlsli"
#ifdef RESIDENT_SRP
[[vk::binding(0, 2)]] Texture2D<float4> Atlas : register(t0, space2);
[[vk::binding(1, 2)]] SamplerState AtlasSampler : register(s1, space2);
#ifndef ALPHA_ONLY
[[vk::binding(2, 2)]] Texture2D<float4> Lightmap : register(t2, space2);
[[vk::binding(3, 2)]] SamplerState LightSampler : register(s3, space2);
#endif
#else
[[vk::binding(1, 1)]] Texture2D<float4> Atlas : register(t0, space1);
[[vk::binding(3, 1)]] SamplerState AtlasSampler : register(s0, space1);
#ifndef ALPHA_ONLY
[[vk::binding(2, 1)]] Texture2D<float4> Lightmap : register(t1, space1);
[[vk::binding(4, 1)]] SamplerState LightSampler : register(s1, space1);
#endif
#endif
struct Vertex {
    float3 position : POSITION;
    float4 color : COLOR;
    float2 uv : TEXCOORD0;
#ifndef ALPHA_ONLY
    uint2 light : TEXCOORD1;
#endif
    int3 origin : TEXCOORD2;
#ifndef ALPHA_ONLY
    uint fadeStart : TEXCOORD3;
#endif
};
struct Pixel {
    float4 position : SV_Position;
    float4 color : COLOR;
    float2 uv : TEXCOORD0;
#ifndef ALPHA_ONLY
    float3 fog : TEXCOORD1;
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
    output.position = mul(Projection, mul(View, float4(position, 1)));
    output.position.y *= CameraFraction.w;
#ifdef ALPHA_ONLY
    output.color = input.color;
#else
    float2 lightUV = clamp(input.light / 256.0 + 0.5 / 16.0, 0.5 / 16.0, 15.5 / 16.0);
    output.color = input.color * Lightmap.SampleLevel(LightSampler, lightUV, 0);
    output.fog = float3(length(position), max(length(position.xz), abs(position.y)),
        lerp(1, terrainVisibility(input.fadeStart), saturate((length(position) - 16) / 16)));
#endif
    output.uv = input.uv;
    return output;
}
float linearFog(float distance, float start, float end) {
    return distance <= start ? 0 : distance >= end ? 1 : (distance - start) / (end - start);
}
#include "common/mc_atlas.hlsli"
float4 terrainColor(Pixel input) {
    float4 color=mcSampleAtlas(Atlas, AtlasSampler, input.uv, AtlasSizeAndInverse.xy, AtlasSizeAndInverse.zw, CameraBlock.w != 0)*input.color;
#ifndef ALPHA_ONLY
    color=lerp(FogColor*float4(1,1,1,color.a),color,input.fog.z);
#endif
#ifdef ALPHA_CUTOFF
    if(color.a<ALPHA_CUTOFF) discard;
#endif
    return color;
}
#ifndef ALPHA_ONLY
float4 applyFog(Pixel input,float4 color,bool premultiplied) {
    float fog=max(linearFog(input.fog.x,FogDistances.x,FogDistances.y),
                  linearFog(input.fog.y,FogDistances.z,FogDistances.w));
    color.rgb=lerp(color.rgb,FogColor.rgb*(premultiplied?color.a:1),fog*FogColor.a);
    return color;
}
#endif
