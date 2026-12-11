#include <core/platform.hlsli>
#pragma radray_keyword_group TEXTURE "SOLID" "SAMPLED"
#define SOLID 0
#define SAMPLED 1
#include "common/mc_transforms.hlsli"

#ifdef LC_HDR_CROSSHAIR
VK_BINDING(4, 2) Texture2D<float4> SceneColor : register(t4, space2);
#endif
#if TEXTURE == SAMPLED
VK_BINDING(2, 2) Texture2D<float4> Sampler0 : register(t2, space2);
VK_BINDING(3, 2) SamplerState Sampler0State : register(s3, space2);
#endif

struct Vertex {
    VK_LOCATION(0) float3 position : TEXCOORD0;
    VK_LOCATION(1) float4 color : TEXCOORD1;
#if TEXTURE == SAMPLED
    VK_LOCATION(2) float2 uv : TEXCOORD2;
#endif
};

struct Pixel {
    float4 position : SV_Position;
    VK_LOCATION(0) float4 color : COLOR;
#if TEXTURE == SAMPLED
    VK_LOCATION(1) float2 uv : TEXCOORD0;
#endif
};

[shader("vertex")]
Pixel VSMain(Vertex input) {
    Pixel output;
    output.position = mcClipPosition(input.position);
    output.color = input.color;
#if TEXTURE == SAMPLED
    output.uv = input.uv;
#endif
    return output;
}

[shader("pixel")]
float4 PSMain(Pixel input) : SV_Target0 {
    float4 color = input.color;
#if TEXTURE == SAMPLED
    color *= Sampler0.Sample(Sampler0State, input.uv);
#endif
    if (color.a == 0) discard;
    color *= ColorModulator;
#if defined(LC_HDR_CROSSHAIR)
    float3 reference = SceneColor.Load(int3(input.position.xy, 0)).rgb;
    float3 inverted = color.rgb * (1 - reference) + reference * (1 - color.rgb);
    return float4(inverted * color.a, color.a);
#elif defined(LC_HDR_VIGNETTE)
    return float4(0, 0, 0, saturate(max(color.r, max(color.g, color.b))));
#else
    return color;
#endif
}
