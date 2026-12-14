#include <core/platform.hlsli>
#define FORWARD 0
#define BOUNDS 1
#define TRANSMITTANCE 2
#define ACCUMULATE 3
#define SOLID 0
#define CUTOUT 1
#define TRANSLUCENT 2
#include "common/mc_fog_oit.hlsli"
#if defined(LUCIORA_URP) && (PHASE == FORWARD || PHASE == ACCUMULATE)
#define URP_BLOCK_LIGHTING
#include "urp/surface.hlsli"
#endif

#if PHASE == FORWARD || PHASE == ACCUMULATE
VK_BINDING(5, 2) Texture2D<float4> Sampler2 : register(t5, space2);
VK_BINDING(6, 2) SamplerState Sampler2State : register(s6, space2);
#endif
struct BlockVertex {
    VK_LOCATION(0) float3 position : TEXCOORD0;
    VK_LOCATION(1) float4 color : TEXCOORD1;
    VK_LOCATION(2) float2 uv : TEXCOORD2;
#if PHASE == FORWARD || PHASE == ACCUMULATE
    VK_LOCATION(3) int2 light : TEXCOORD3;
#endif
};

struct BlockPixel {
    Pixel base;
#ifdef URP_BLOCK_LIGHTING
    VK_LOCATION(3) float2 rawLight : TEXCOORD2;
    VK_LOCATION(4) float3 lightmap : TEXCOORD3;
#endif
};

[shader("vertex")]
BlockPixel VSMain(BlockVertex input) {
    float3 position = input.position + ModelOffset;
    BlockPixel output;
    output.base.position = mcClipPosition(position);
    output.base.color = mcWorldColor(input.color);
    output.base.uv = input.uv;
#if PHASE == FORWARD || PHASE == ACCUMULATE
    output.base.fogDistance = float2(length(position), max(length(position.xz), abs(position.y)));
    float4 lighting = Sampler2.SampleLevel(Sampler2State, mcLightmapUV(input.light), 0);
#ifdef URP_BLOCK_LIGHTING
    output.rawLight = float2(input.light) / 240;
    output.lightmap = lighting.rgb;
    if (WorldEnvironment == 0)
#endif
        output.base.color *= lighting;
#endif
    return output;
}

[shader("pixel")]
MC_PHASE_TARGET PSMain(BlockPixel input) MC_PHASE_SEMANTIC {
    float4 color = Sampler0.Sample(Sampler0State, input.base.uv) * input.base.color * ColorModulator;
#if SURFACE == CUTOUT
    if (color.a < 0.5) discard;
#elif SURFACE == TRANSLUCENT
    if (color.a < 0.1) discard;
#endif
#ifdef URP_BLOCK_LIGHTING
    if (WorldEnvironment != 0) {
        float3 p = urpPosition(input.base.position.xyz);
        color.rgb = urpShade(urpIntrinsic(0, color.rgb, 1, 0), p, urpNormal(p), input.rawLight, input.lightmap, 0);
    }
#endif
    return mcFoggedFragment(input.base, color);
}
