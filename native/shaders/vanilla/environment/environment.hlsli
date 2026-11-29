#include <core/platform.hlsli>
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
VK_BINDING(5, 2) Texture2D<float4> Sampler1 : register(t5, space2);
VK_BINDING(6, 2) SamplerState Sampler1State : register(s6, space2);
VK_BINDING(7, 2) cbuffer Globals : register(b7, space2) { float GameTime : packoffset(c1.w); };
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
#ifndef __spirv__
// Preserve the original float-rounded radians before evaluating sin and cos at these large angles.
static const float2 layerRotations[16] = {
    float2(0.9396944712, 0.3420150594), float2(0.7193391116, 0.6946590836),
    float2(0.3089987293, 0.9510624508), float2(-0.2419696633, 0.9702838152),
    float2(-0.7661029771, 0.6427178452), float2(-0.9999999755, 0.0002214943),
    float2(-0.7192785930, -0.6947217469), float2(0.0346987876, -0.9993978158),
    float2(0.8089513066, -0.5878756531), float2(0.9395710207, 0.3423540522),
    float2(0.1743893275, 0.9846767807), float2(-0.8087194464, 0.5881945742),
    float2(-0.8485024503, -0.5291914510), float2(0.2420622409, -0.9702607235),
    float2(0.9999990139, -0.0014043837), float2(0.1752224926, 0.9845288610)
};
#endif
#endif

struct EnvironmentVertex {
    VK_LOCATION(0) float3 position : TEXCOORD0;
#if EFFECT == BORDER
    VK_LOCATION(1) float2 uv : TEXCOORD1;
#endif
};
struct EnvironmentPixel {
    Pixel base;
#if EFFECT == PORTAL || EFFECT == GATEWAY
    VK_LOCATION(3) float4 projected : TEXCOORD2;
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
#ifdef __spirv__
        sincos(radians((layer * layer * 4321 + layer * 9) * 2), s, c);
#else
        c = layerRotations[i].x;
        s = layerRotations[i].y;
#endif
#ifndef __spirv__
        float2 rotated = float2(uv.x * c - uv.y * s, uv.x * s + uv.y * c);
#endif
        float2 translation = float2(17 / layer, (2 + layer / 1.5) * (GameTime * 1.5));
#ifdef __spirv__
        // Keep the layer transform in homogeneous coordinates through the texture projection.
        float scale = (4.5 - layer / 4.0) * 2;
        float2 scaledRotation = float2(c, s) * scale * 0.5;
        float2 offset = translation * 0.5 + 0.25;
        float3 projected = input.projected.xyw;
        float2 xy = float2(dot(float3(scaledRotation.x, -scaledRotation.y, offset.x), projected),
                           dot(float3(scaledRotation.y, scaledRotation.x, offset.y), projected));
        float2 layerUV = xy / projected.z;
#else
        float2 layerUV = (rotated * ((4.5 - layer / 4.0) * 2) + translation) * 0.5 + 0.25;
#endif
        color += Sampler1.Sample(Sampler1State, layerUV).rgb * layerColors[i];
    }
    return mcFoggedFragment(input.base, float4(color, 1));
#endif
}
