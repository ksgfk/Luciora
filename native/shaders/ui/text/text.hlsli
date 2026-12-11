#include <core/platform.hlsli>
#define FORWARD 0
#define BOUNDS 1
#define TRANSMITTANCE 2
#define ACCUMULATE 3
#define WORLD 1
#define SEE_THROUGH 2
#define BITMAP 1
#define GRAYSCALE 2
#include "common/mc_fog_oit.hlsli"

#if LIGHT == WORLD
VK_BINDING(5, 2) Texture2D<float4> Sampler2 : register(t5, space2);
VK_BINDING(6, 2) SamplerState Sampler2State : register(s6, space2);
#endif

struct TextVertex {
    VK_LOCATION(0) float3 position : TEXCOORD0;
    VK_LOCATION(1) float4 color : TEXCOORD1;
    VK_LOCATION(2) float2 uv : TEXCOORD2;
#if LIGHT == WORLD
    VK_LOCATION(3) int2 light : TEXCOORD3;
#endif
};

[shader("vertex")]
Pixel VSMain(TextVertex input) {
    Pixel output = (Pixel)0;
    output.position = mcClipPosition(input.position);
    output.uv = input.uv;
    output.color = mcWorldColor(input.color);
#if LIGHT == WORLD
    output.color *= Sampler2.SampleLevel(Sampler2State, mcLightmapUV(input.light), 0);
#if PHASE == FORWARD || PHASE == ACCUMULATE
    output.fogDistance = float2(length(input.position), max(length(input.position.xz), abs(input.position.y)));
#endif
#endif
    return output;
}

[shader("pixel")]
MC_PHASE_TARGET PSMain(Pixel input) MC_PHASE_SEMANTIC {
    float4 texel = Sampler0.Sample(Sampler0State, input.uv);
#if GLYPH == GRAYSCALE
    texel = texel.rrrr;
#else
    texel = mcWorldColor(texel);
#endif
    float4 color = texel * input.color * ColorModulator;
    if (color.a < 0.1) discard;
#if LIGHT == WORLD
    return mcFoggedFragment(input, color);
#else
    return color;
#endif
}
