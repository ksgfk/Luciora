#include <core/platform.hlsli>
#define IMMEDIATE 0
#define INSTANCED 1
#define FORWARD 0
#define BOUNDS 1
#define TRANSMITTANCE 2
#define ACCUMULATE 3

#define ARMOR 1
#define ARMOR_GLINT 2
#define BANNER 3
#define WIND 4
#define BEAM 5
#define SWIRL 6
#define TWO_SIDED 7
#define CUTOUT 8
#define DISSOLVING 9
#define SOLID 10
#define SOLID_GLINT 11
#define EMISSIVE_TWO_SIDED 12
#define EYES 13
#define EYES_CUTOUT 14
#define CUTOUT_GLINT 15
#define CUTOUT_GLINT_SPECIAL 16

#define FULL_COLOR (PHASE == FORWARD || PHASE == ACCUMULATE)
#define PER_FACE (FULL_COLOR && (STYLE == ARMOR || STYLE == ARMOR_GLINT || STYLE == TWO_SIDED || STYLE == DISSOLVING || STYLE == EMISSIVE_TWO_SIDED))
#define LIT (FULL_COLOR && STYLE != WIND && STYLE != SWIRL && STYLE != EYES && STYLE != EYES_CUTOUT)
#define LIGHTMAP (FULL_COLOR && STYLE != SWIRL && STYLE != EYES && STYLE != EYES_CUTOUT && STYLE != EMISSIVE_TWO_SIDED)
#define OVERLAY (FULL_COLOR && (STYLE == SOLID || STYLE == SOLID_GLINT || STYLE == CUTOUT || STYLE == CUTOUT_GLINT || STYLE == CUTOUT_GLINT_SPECIAL || STYLE == TWO_SIDED || STYLE == DISSOLVING || STYLE == EMISSIVE_TWO_SIDED))
#define GLINT (STYLE == ARMOR_GLINT || STYLE == SOLID_GLINT || STYLE == CUTOUT_GLINT || STYLE == CUTOUT_GLINT_SPECIAL)
#if STYLE == SWIRL && PHASE != FORWARD
#define MC_OIT_ADDITIVE
#endif

#include "common/mc_fog_oit.hlsli"
#if LIT
VK_BINDING(5, 2) cbuffer Lighting : register(b5, space2) { float4 Light0; float4 Light1; };
#endif
#if LIGHTMAP
VK_BINDING(6, 2) Texture2D<float4> Sampler2 : register(t6, space2);
VK_BINDING(7, 2) SamplerState Sampler2State : register(s7, space2);
#endif
#if OVERLAY
VK_BINDING(8, 2) Texture2D<float4> Sampler1 : register(t8, space2);
#endif
#if STYLE == DISSOLVING
VK_BINDING(9, 2) Texture2D<float4> DissolveMaskSampler : register(t9, space2);
VK_BINDING(10, 2) SamplerState DissolveMaskSamplerState : register(s10, space2);
#endif
#if GLINT
VK_BINDING(11, 2) cbuffer Globals : register(b11, space2) { float GlintAlpha : packoffset(c0.w); };
VK_BINDING(12, 2) Texture2D<float4> GlintSampler : register(t12, space2);
VK_BINDING(13, 2) SamplerState GlintSamplerState : register(s13, space2);
#endif

struct EntityVertex {
#if GEOMETRY == INSTANCED
    VK_LOCATION(0) float3 local : TEXCOORD0;
    VK_LOCATION(1) float2 uv : TEXCOORD1;
    VK_LOCATION(3) float4 row0 : TEXCOORD3;
    VK_LOCATION(4) float4 row1 : TEXCOORD4;
    VK_LOCATION(5) float4 row2 : TEXCOORD5;
    VK_LOCATION(6) float4 color : TEXCOORD6;
#if LIT
    VK_LOCATION(2) float4 localNormal : TEXCOORD2;
    VK_LOCATION(9) float4 normalX : TEXCOORD9;
    VK_LOCATION(10) float4 normalY : TEXCOORD10;
    VK_LOCATION(11) float4 normalZ : TEXCOORD11;
#endif
#if OVERLAY
    VK_LOCATION(7) int2 overlay : TEXCOORD7;
#endif
#if LIGHTMAP
    VK_LOCATION(8) int2 light : TEXCOORD8;
#endif
#else
    VK_LOCATION(0) float3 position : TEXCOORD0;
    VK_LOCATION(1) float4 color : TEXCOORD1;
    VK_LOCATION(2) float2 uv : TEXCOORD2;
#if OVERLAY
    VK_LOCATION(3) int2 overlay : TEXCOORD3;
#endif
#if LIGHTMAP
    VK_LOCATION(4) int2 light : TEXCOORD4;
#endif
#if LIT
    VK_LOCATION(5) float3 normal : TEXCOORD5;
#endif
#if STYLE == CUTOUT_GLINT_SPECIAL
    VK_LOCATION(6) float2 glintUv : TEXCOORD6;
#endif
#endif
};

struct EntityPixel {
    Pixel base;
#if PER_FACE
    VK_LOCATION(3) float4 backColor : TEXCOORD2;
#endif
#if LIGHTMAP
    VK_LOCATION(4) float4 light : TEXCOORD3;
#endif
#if OVERLAY
    VK_LOCATION(5) float4 overlay : TEXCOORD4;
#endif
#if GLINT
    VK_LOCATION(6) float2 glintUv : TEXCOORD5;
#endif
};

float4 litColor(float2 light, float4 color) {
    float2 positive = max(light, 0);
    return float4(color.rgb * min(1, (positive.x + positive.y) * 0.6 + 0.4), color.a);
}

[shader("vertex")]
EntityPixel VSMain(EntityVertex input) {
    EntityPixel output;
#if GEOMETRY == INSTANCED
    // Match the rounded steps of the default JOML position transform before projection.
    precise float3 position = float3(
        input.row0.x * input.local.x + (input.row0.y * input.local.y + (input.row0.z * input.local.z + input.row0.w)),
        input.row1.x * input.local.x + (input.row1.y * input.local.y + (input.row1.z * input.local.z + input.row1.w)),
        input.row2.x * input.local.x + (input.row2.y * input.local.y + (input.row2.z * input.local.z + input.row2.w)));
#if LIT
    float3 normal = input.localNormal.x * input.normalX.xyz + input.localNormal.y * input.normalY.xyz + input.localNormal.z * input.normalZ.xyz;
#endif
#else
    float3 position = input.position;
#if LIT
    float3 normal = input.normal;
#endif
#endif
    output.base.position = mcClipPosition(position);
#if FULL_COLOR
    output.base.fogDistance = float2(length(position), max(length(position.xz), abs(position.y)));
#endif
#if LIT
    float2 light = float2(dot(Light0.xyz, normal), dot(Light1.xyz, normal));
    output.base.color = litColor(light, input.color);
#if PER_FACE
    output.backColor = litColor(-light, input.color);
#endif
#else
    output.base.color = input.color;
#endif
#if LIGHTMAP
    output.light = Sampler2.SampleLevel(Sampler2State, mcLightmapUV(input.light), 0);
#endif
#if OVERLAY
    output.overlay = Sampler1.Load(int3(input.overlay, 0));
#endif
#if STYLE == WIND || STYLE == SWIRL
    output.base.uv = mul(TextureMat, float4(input.uv, 0, 1)).xy;
#else
    output.base.uv = input.uv;
#endif
#if GLINT
#if STYLE == CUTOUT_GLINT_SPECIAL
    output.glintUv = mul(TextureMat, float4(input.glintUv, 0, 1)).xy;
#else
    output.glintUv = mul(TextureMat, float4(input.uv, 0, 1)).xy;
#endif
#endif
    return output;
}

[shader("pixel")]
MC_PHASE_TARGET PSMain(EntityPixel input
#if PER_FACE
                       , bool front : SV_IsFrontFace
#endif
                       ) MC_PHASE_SEMANTIC {
#if defined(MC_OIT_ADDITIVE) && PHASE == TRANSMITTANCE
    discard;
    return (OitCoefficients)0;
#else
    float4 color = Sampler0.Sample(Sampler0State, input.base.uv);
#ifdef MC_OIT_ADDITIVE
    color.a = min(0.99, color.a);
#endif
#if STYLE != SOLID && STYLE != SOLID_GLINT && STYLE != BANNER && STYLE != EYES
    if (color.a < 0.1) discard;
#endif
#if PER_FACE
    float4 vertexColor = front ? input.base.color : input.backColor;
#else
    float4 vertexColor = input.base.color;
#endif
#if STYLE == DISSOLVING
    if (vertexColor.a < DissolveMaskSampler.Sample(DissolveMaskSamplerState, input.base.uv).a) discard;
    vertexColor.a = 1;
#endif
    color *= vertexColor * ColorModulator;
#if GLINT
    color.a = max(color.a, GlintAlpha);
#endif
#if OVERLAY
    color.rgb = lerp(input.overlay.rgb, color.rgb, input.overlay.a);
#endif
#if LIGHTMAP
    color *= input.light;
#endif
#if GLINT
    float3 glint = GlintAlpha * GlintSampler.Sample(GlintSamplerState, input.glintUv).rgb;
    color.rgb += glint * glint;
#endif
    return mcFoggedFragment(input.base, color);
#endif
}
