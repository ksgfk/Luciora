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

#if defined(LUCIORA_URP) && EFFECT == BORDER && (PHASE == FORWARD || PHASE == ACCUMULATE)
VK_BINDING(5, 0) Texture2D<float4> UrpOpaqueScene : register(t5, space0);

float3 urpBarrier(float3 p, float2 uv, float3 color, float2 slope) {
    uint w, h;
    UrpOpaqueScene.GetDimensions(w, h);
    if (w != uint(ViewportRect.x) || h != uint(ViewportRect.y)) return color;
    float4 behind = UrpOpaqueScene.Load(int3(uv * ViewportRect.xy, 0));
    float distance = length(p);
    float gap = max(0, behind.a - distance);
    float contact = exp2(-gap / max(.042, 1.5 * distance * ViewportRect.w));
    float2 nearest = min(abs(p.xz - RelativeWorldBorder.xz), abs(p.xz - RelativeWorldBorder.yw));
    float facing = dot(abs(urpSafeUnit(p).xz), nearest.x < nearest.y ? float2(1, 0) : float2(0, 1));
    // Refraction is a signed radiance difference because this pass uses
    // additive blending. An occluder in front of the field cannot contribute.
    float2 offset = slope * (.012 * min(1, gap)) * float2(ViewportRect.y * ViewportRect.z, 1);
    float2 dest = saturate(uv + offset);
    float4 bent = UrpOpaqueScene.SampleLevel(LinearClampSampler, dest, 0);
    float3 shift = bent.a > distance ? bent.rgb - behind.rgb : 0;
    float edge = (1 - facing) * (1 - facing);
    return color * (1.4 + 2 * edge + 6 * contact) + shift * (1 - contact);
}
#endif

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
    float4 clip = mcRawClipPosition(input.position);
    output.base.position = lcTargetClip(clip);
    output.base.fogDistance = float2(length(input.position), max(length(input.position.xz), abs(input.position.y)));
#if EFFECT == PORTAL || EFFECT == GATEWAY
    output.projected = lcClipToUvProj(clip);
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
    // Zero is the identity for both additive log-transmittance targets.
    return (OitBins)0;
#else
    float4 color = Sampler0.Sample(Sampler0State, input.base.uv);
#if defined(LUCIORA_URP) && PHASE != BOUNDS
    float2 slope = float2(ddx_fine(color.a), ddy_fine(color.a));
#endif
    if (color.a == 0) discard;
#if PHASE != BOUNDS
    color *= ColorModulator;
#ifdef LUCIORA_URP
    if (WorldEnvironment != 0)
        color.rgb = urpBarrier(urpPosition(input.base.position.xyz), input.base.position.xy * ViewportRect.zw, color.rgb, slope);
#endif
#endif
    return mcFoggedFragment(input.base, color);
#endif
#else
    float2 uv = input.projected.xy / input.projected.w;
    float3 color = Sampler0.Sample(Sampler0State, uv).rgb * layerColors[0];
    const int layers = EFFECT == PORTAL ? 15 : 16;
    for (int i = 0; i < layers; ++i) {
        float layer = float(i + 1);
        float2 translation = float2(17 / layer, (2 + layer / 1.5) * (GameTime * 1.5));
        // Keep the layer transform in homogeneous coordinates through the texture projection.
        float scale = (4.5 - layer / 4.0) * 2;
        float2 scaledRotation = layerRotations[i] * scale * 0.5;
        float2 offset = translation * 0.5 + 0.25;
        float3 projected = input.projected.xyw;
        float2 xy = float2(dot(float3(scaledRotation.x, -scaledRotation.y, offset.x), projected),
                           dot(float3(scaledRotation.y, scaledRotation.x, offset.y), projected));
        float2 layerUV = xy / projected.z;
        color += Sampler1.Sample(Sampler1State, layerUV).rgb * layerColors[i];
    }
#ifdef LUCIORA_URP
    if (WorldEnvironment != 0) {
        float stars = dot(color, float3(.2126, .7152, .0722));
        color *= (EFFECT == GATEWAY ? 6 : 4) * (1 + 3 * stars);
        color += SkyColorEndFlash.w * sqrt(color) * float3(2.4, 1.3, 3.2);
    }
#endif
    return mcFoggedFragment(input.base, float4(color, 1));
#endif
}
