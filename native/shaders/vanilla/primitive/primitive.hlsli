#include <core/platform.hlsli>
#define FORWARD 0
#define BOUNDS 1
#define TRANSMITTANCE 2
#define ACCUMULATE 3

#define COLOR_ONLY 0
#define TEXTURE_ONLY 2
#define OUTLINE 3
#define WATER_MASK 4
#define CRUMBLING 5
#define BEACON 6
#define LIGHTNING 7
#define LEASH 8
#define GLINT 9
#define HAS_COLOR (EFFECT == COLOR_ONLY || EFFECT == OUTLINE || EFFECT == CRUMBLING || EFFECT == BEACON || EFFECT == LIGHTNING || EFFECT == LEASH)
#define HAS_UV (EFFECT == TEXTURE_ONLY || EFFECT == OUTLINE || EFFECT == CRUMBLING || EFFECT == BEACON || EFFECT == GLINT)
#if EFFECT == LIGHTNING
#define MC_OIT_ADDITIVE
#define MC_PIXEL_FOG_DISTANCE
#endif
#if EFFECT == COLOR_ONLY || EFFECT == LIGHTNING
#define MC_UNFOGGED
#endif
#if EFFECT == LEASH
#define MC_FLAT_COLOR
#endif
#include "common/mc_fog_oit.hlsli"
#if defined(LUCIORA_URP) && EFFECT == GLINT
#include "urp/glint.hlsli"
#endif

#if EFFECT == LEASH
VK_BINDING(5, 2) Texture2D<float4> Sampler2 : register(t5, space2);
VK_BINDING(6, 2) SamplerState Sampler2State : register(s6, space2);
#elif EFFECT == GLINT
VK_BINDING(7, 2) cbuffer Globals : register(b7, space2) { float GlintAlpha : packoffset(c0.w); };
#endif

struct PrimitiveVertex {
    VK_LOCATION(0) float3 position : TEXCOORD0;
#if HAS_COLOR
    VK_LOCATION(1) float4 color : TEXCOORD1;
#endif
#if HAS_UV
    VK_LOCATION(2) float2 uv : TEXCOORD2;
#endif
#if EFFECT == LEASH
    VK_LOCATION(3) int2 light : TEXCOORD3;
#endif
};

[shader("vertex")]
Pixel VSMain(PrimitiveVertex input) {
    Pixel output = (Pixel)0;
    output.position = mcClipPosition(input.position);
#if HAS_COLOR
    output.color = mcWorldColor(input.color);
#endif
#if EFFECT == LEASH
    output.color *= ColorModulator * Sampler2.SampleLevel(Sampler2State, mcLightmapUV(input.light), 0);
#endif
#if EFFECT == LIGHTNING || ((EFFECT == CRUMBLING || EFFECT == LEASH || EFFECT == GLINT) && (PHASE == FORWARD || PHASE == ACCUMULATE))
    output.fogDistance = float2(length(input.position), max(length(input.position.xz), abs(input.position.y)));
#endif
#if EFFECT == GLINT
    output.uv = mul(TextureMat, float4(input.uv, 0, 1)).xy;
#elif HAS_UV
    output.uv = input.uv;
#endif
    return output;
}

[shader("pixel")]
MC_PHASE_TARGET PSMain(Pixel input) MC_PHASE_SEMANTIC {
#if EFFECT == WATER_MASK
    return input.position.zzzz;
#elif EFFECT == LEASH
    return mcFoggedFragment(input, input.color);
#elif EFFECT == COLOR_ONLY
    if (input.color.a == 0) discard;
    return mcFoggedFragment(input, input.color * ColorModulator);
#elif EFFECT == LIGHTNING
#if PHASE == TRANSMITTANCE
    // Zero is the identity for both additive log-transmittance targets.
    return (OitBins)0;
#else
    float4 color = input.color * ColorModulator * (1 - mcFogValue(input.fogDistance));
#if defined(LUCIORA_URP) && PHASE != BOUNDS
    if (WorldEnvironment) color.rgb *= 16;
#endif
    return mcFoggedFragment(input, color);
#endif
#else
    float4 sampled = Sampler0.Sample(Sampler0State, input.uv);
#if EFFECT == OUTLINE
    if (sampled.a == 0) discard;
    return float4(ColorModulator.rgb * input.color.rgb, ColorModulator.a);
#elif EFFECT == TEXTURE_ONLY
    if (sampled.a == 0) discard;
    return sampled * ColorModulator;
#elif EFFECT == GLINT
    float4 color = sampled * ColorModulator;
    if (color.a < 0.1) discard;
#ifdef LUCIORA_URP
    if (WorldEnvironment) {
        float3 p = urpPosition(input.position.xyz);
        float3 normal = urpSafeUnit(cross(ddx_fine(p), ddy_fine(p)));
        // GLINT uses SrcColor + One. Invert that factor for the desired linear radiant exitance.
        return float4(sqrt(max(0, urpGlint(color.rgb, input.uv, p, normal, GlintAlpha))), color.a);
    }
#endif
    return float4(color.rgb * ((1 - mcFogValue(input.fogDistance)) * GlintAlpha), color.a);
#elif EFFECT == CRUMBLING
    float4 color = sampled * input.color;
    if (color.a < 0.1) discard;
#if PHASE != BOUNDS
    color *= ColorModulator;
#endif
    return mcFoggedFragment(input, color);
#elif EFFECT == BEACON
#if PHASE == FORWARD || PHASE == ACCUMULATE
    input.fogDistance = lcClipW(input.position).xx;
#ifdef LUCIORA_URP
    if (WorldEnvironment) sampled.rgb *= 4;
#endif
#endif
    return mcFoggedFragment(input, sampled * input.color * ColorModulator);
#endif
#endif
}
