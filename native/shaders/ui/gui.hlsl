#pragma radray_keyword_group TEXTURE "SOLID" "SAMPLED"
#define SOLID 0
#define SAMPLED 1
#include "common/mc_transforms.hlsli"

#if TEXTURE == SAMPLED
[[vk::binding(2, 2)]] Texture2D<float4> Sampler0 : register(t2, space2);
[[vk::binding(3, 2)]] SamplerState Sampler0State : register(s3, space2);
#endif

struct Vertex {
    float3 position : TEXCOORD0;
    float4 color : TEXCOORD1;
#if TEXTURE == SAMPLED
    float2 uv : TEXCOORD2;
#endif
};

struct Pixel {
    float4 position : SV_Position;
    float4 color : COLOR;
#if TEXTURE == SAMPLED
    float2 uv : TEXCOORD0;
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
    return color * ColorModulator;
}
