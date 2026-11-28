#define FORWARD 0
#define BOUNDS 1
#define TRANSMITTANCE 2
#define ACCUMULATE 3
#define SKY 0
#define BORDER 1
#define PORTAL 2
#define GATEWAY 3
#if EFFECT == BORDER
#define MC_UNFOGGED
#define MC_OIT_ADDITIVE
#endif
#include "common/mc_fog_oit.hlsli"

#if EFFECT == PORTAL || EFFECT == GATEWAY
[[vk::binding(5, 2)]] Texture2D<float4> Sampler1 : register(t5, space2);
[[vk::binding(6, 2)]] SamplerState Sampler1State : register(s6, space2);
[[vk::binding(7, 2)]] cbuffer Globals : register(b7, space2) { float GameTime : packoffset(c1.w); };
static const float3 layerColors[16] = {
    float3(0.022087, 0.098399, 0.110818), float3(0.011892, 0.095924, 0.089485),
    float3(0.027636, 0.101689, 0.100326), float3(0.046564, 0.109883, 0.114838),
    float3(0.064901, 0.117696, 0.097189), float3(0.063761, 0.086895, 0.123646),
    float3(0.084817, 0.111994, 0.166380), float3(0.097489, 0.154120, 0.091064),
    float3(0.106152, 0.131144, 0.195191), float3(0.097721, 0.110188, 0.187229),
    float3(0.133516, 0.138278, 0.148582), float3(0.070006, 0.243332, 0.235792),
    float3(0.196766, 0.142899, 0.214696), float3(0.047281, 0.315338, 0.321970),
    float3(0.204675, 0.390010, 0.302066), float3(0.080955, 0.314821, 0.661491)
};
#endif

struct EnvironmentVertex {
    float3 position : TEXCOORD0;
#if EFFECT == BORDER
    float2 uv : TEXCOORD1;
#endif
};
struct EnvironmentPixel {
    Pixel base;
#if EFFECT == PORTAL || EFFECT == GATEWAY
    float4 projected : TEXCOORD2;
#endif
};
[shader("vertex")]
EnvironmentPixel VSMain(EnvironmentVertex input) {
    EnvironmentPixel output = (EnvironmentPixel)0;
#if EFFECT == BORDER
    output.base.position = mcClipPosition(input.position + ModelOffset);
    output.base.uv = mul(TextureMat, float4(input.uv, 0, 1)).xy;
#else
    output.base.position = mcClipPosition(input.position);
    output.base.fogDistance = float2(length(input.position), max(length(input.position.xz), abs(input.position.y)));
#if EFFECT == PORTAL || EFFECT == GATEWAY
    float4 clip = output.base.position;
#ifndef __spirv__
    clip.y = -clip.y;
#endif
    output.projected = float4((clip.xy + clip.ww) * 0.5, clip.zw);
#endif
#endif
    return output;
}

[shader("pixel")]
MC_PHASE_TARGET PSMain(EnvironmentPixel input) MC_PHASE_SEMANTIC {
#if EFFECT == SKY
    float2 distance = input.base.fogDistance;
    float fog = max(linearFogValue(distance.x, 0, FogSkyEnd), linearFogValue(distance.y, FogSkyEnd, FogSkyEnd));
    return float4(lerp(ColorModulator.rgb, FogColor.rgb, fog * FogColor.a), ColorModulator.a);
#elif EFFECT == BORDER
#if PHASE == TRANSMITTANCE
    discard;
    return (OitCoefficients)0;
#else
    float4 color = Sampler0.Sample(Sampler0State, input.base.uv);
    if (color.a == 0) discard;
#if PHASE != BOUNDS
    color *= ColorModulator;
#endif
    return mcFoggedFragment(input.base, color);
#endif
#else
    float2 uv = input.projected.xy / input.projected.w;
    float3 color = Sampler0.Sample(Sampler0State, uv).rgb * layerColors[0];
    const int layers = EFFECT == PORTAL ? 15 : 16;
    for (int i = 0; i < layers; ++i) {
        float layer = float(i + 1);
        float s, c;
        sincos(radians((layer * layer * 4321 + layer * 9) * 2), s, c);
        float2 rotated = float2(uv.x * c - uv.y * s, uv.x * s + uv.y * c);
        float2 translation = float2(17 / layer, (2 + layer / 1.5) * (GameTime * 1.5));
        float2 layerUV = (rotated * ((4.5 - layer / 4.0) * 2) + translation) * 0.5 + 0.25;
        color += Sampler1.Sample(Sampler1State, layerUV).rgb * layerColors[i];
    }
    return mcFoggedFragment(input.base, float4(color, 1));
#endif
}
