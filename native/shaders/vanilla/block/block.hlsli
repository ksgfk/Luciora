#include <core/platform.hlsli>
#define FORWARD 0
#define BOUNDS 1
#define TRANSMITTANCE 2
#define ACCUMULATE 3
#define SOLID 0
#define CUTOUT 1
#define TRANSLUCENT 2
#include "common/mc_fog_oit.hlsli"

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

[shader("vertex")]
Pixel VSMain(BlockVertex input) {
    float3 position = input.position + ModelOffset;
    Pixel output;
    output.position = mcClipPosition(position);
    output.color = mcWorldColor(input.color);
    output.uv = input.uv;
#if PHASE == FORWARD || PHASE == ACCUMULATE
    output.fogDistance = float2(length(position), max(length(position.xz), abs(position.y)));
    output.color *= Sampler2.SampleLevel(Sampler2State, mcLightmapUV(input.light), 0);
#endif
    return output;
}

[shader("pixel")]
MC_PHASE_TARGET PSMain(Pixel input) MC_PHASE_SEMANTIC {
    float4 color = Sampler0.Sample(Sampler0State, input.uv) * input.color * ColorModulator;
#if SURFACE == CUTOUT
    if (color.a < 0.5) discard;
#elif SURFACE == TRANSLUCENT
    if (color.a < 0.1) discard;
#endif
    return mcFoggedFragment(input, color);
}
