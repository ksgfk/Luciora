#include <core/platform.hlsli>
#pragma radray_keyword_group EFFECT "BITS" "BLIT" "BOX_BLUR" "COLOR_CONVOLVE" "OUTLINE_BLUR" "SOBEL" "INVERT" "SPIDERCLIP"
#define BITS 0
#define BLIT 1
#define BOX_BLUR 2
#define COLOR_CONVOLVE 3
#define OUTLINE_BLUR 4
#define SOBEL 5
#define INVERT 6
#define SPIDERCLIP 7

VK_BINDING(0, 2) Texture2D<float4> InSampler : register(t0, space2);
VK_BINDING(1, 2) SamplerState InSamplerState : register(s1, space2);
VK_BINDING(2, 2) cbuffer SamplerInfo : register(b2, space2) {
    float2 OutSize;
    float2 InSize;
};
#include "common/mc_screenquad.hlsli"

#if EFFECT == BITS
VK_BINDING(3, 2) cbuffer BitsConfig : register(b3, space2) { float Resolution; float MosaicSize; };
#elif EFFECT == BLIT
VK_BINDING(4, 2) cbuffer BlitConfig : register(b4, space2) { float4 ColorModulate; };
#elif EFFECT == BOX_BLUR || EFFECT == OUTLINE_BLUR
VK_BINDING(5, 2) cbuffer BlurConfig : register(b5, space2) { float2 BlurDir; float Radius; };
#if EFFECT == BOX_BLUR
VK_BINDING(6, 2) cbuffer Globals : register(b6, space2) { int MenuBlurRadius : packoffset(c2.z); };
#endif
#elif EFFECT == COLOR_CONVOLVE
VK_BINDING(7, 2) cbuffer ColorConfig : register(b7, space2) { float4 RedMatrix; float4 GreenMatrix; float4 BlueMatrix; };
#elif EFFECT == INVERT
VK_BINDING(8, 2) cbuffer InvertConfig : register(b8, space2) { float InverseAmount; };
#elif EFFECT == SPIDERCLIP
VK_BINDING(9, 2) Texture2D<float4> BlurSampler : register(t9, space2);
VK_BINDING(10, 2) SamplerState BlurSamplerState : register(s10, space2);
VK_BINDING(11, 2) cbuffer RotScaleConfig : register(b11, space2) { float2 InScale; float2 InOffset; float InRotation; };
VK_BINDING(12, 2) cbuffer SpiderConfig : register(b12, space2) { float4 Scissor; float4 Vignette; };
#endif

struct PostPixel {
    float4 position : SV_Position;
    VK_LOCATION(0) float2 uv : TEXCOORD0;
#if EFFECT == SPIDERCLIP
    VK_LOCATION(1) float2 scaled : TEXCOORD1;
#endif
};

[shader("vertex")]
PostPixel VSMain(uint vertex : SV_VertexID) {
    PostPixel pixel;
    pixel.uv = mcScreenQuad(vertex, pixel.position);
#if EFFECT == SPIDERCLIP
    float s, c;
    sincos(InRotation * 0.0174532925, s, c);
    pixel.scaled = float2(pixel.uv.x * c - pixel.uv.y * s, pixel.uv.y * c + pixel.uv.x * s) * InScale + InOffset;
#endif
    return pixel;
}

float4 sampleIn(float2 uv) { return InSampler.Sample(InSamplerState, uv); }
static const float3 LumaWeights = float3(0.3, 0.59, 0.11);

[shader("pixel")]
float4 PSMain(PostPixel pixel) : SV_Target0 {
    float2 uv = pixel.uv;
#if EFFECT == BITS
    float2 mosaic = InSize / MosaicSize;
    float3 color = sampleIn(uv - frac(uv * mosaic) / mosaic).rgb;
    color -= frac(color * Resolution) / Resolution;
    float luma = dot(color, LumaWeights);
    return float4(luma + (color - luma) * 1.5, 1);
#elif EFFECT == BLIT
    return sampleIn(uv) * ColorModulate;
#elif EFFECT == BOX_BLUR || EFFECT == OUTLINE_BLUR
    float2 stepUv = BlurDir / InSize;
#if EFFECT == BOX_BLUR
    float radius = Radius >= 0.5 ? round(Radius) : float(MenuBlurRadius);
#else
    float radius = 2.0;
#endif
    float4 sum = 0;
    for (float offset = -radius + 0.5; offset <= radius; offset += 2)
        sum += sampleIn(uv + stepUv * offset);
    sum += sampleIn(uv + stepUv * radius) * 0.5;
#if EFFECT == BOX_BLUR
    return sum / (radius + 0.5);
#else
    return float4(sum.rgb / (radius + 0.5), sum.a);
#endif
#elif EFFECT == COLOR_CONVOLVE
    float3 rgb = sampleIn(uv).rgb;
    float3 color = float3(dot(rgb, RedMatrix.xyz), dot(rgb, GreenMatrix.xyz), dot(rgb, BlueMatrix.xyz));
    float luma = dot(color, LumaWeights);
    return float4(luma + (color - luma) * 1.8, 1);
#elif EFFECT == SOBEL
    float2 texel = 1.0 / InSize;
    float4 center = sampleIn(uv);
    float4 left = sampleIn(uv - float2(texel.x, 0)), right = sampleIn(uv + float2(texel.x, 0));
    float4 up = sampleIn(uv - float2(0, texel.y)), down = sampleIn(uv + float2(0, texel.y));
    float edge = abs(center.a - left.a) + abs(center.a - right.a) + abs(center.a - up.a) + abs(center.a - down.a);
    float3 color = center.rgb * center.a + left.rgb * left.a + right.rgb * right.a + up.rgb * up.a + down.rgb * down.a;
    return float4(color * 0.2, saturate(edge));
#elif EFFECT == INVERT
    float3 diffuse = saturate(sampleIn(uv).rgb);
    return float4(lerp(diffuse, 1 - diffuse, saturate(InverseAmount)), 1);
#elif EFFECT == SPIDERCLIP
    float2 scaled = pixel.scaled;
    float4 blur = BlurSampler.Sample(BlurSamplerState, uv);
    float4 color = sampleIn(scaled);
    if (any(scaled < Scissor.xy) || any(scaled > Scissor.zw)) color = blur;
    if (scaled.x < Vignette.x) color = lerp(blur, color, (Scissor.x - scaled.x) / (Scissor.x - Vignette.x));
    if (scaled.y < Vignette.y) color = lerp(blur, color, (Scissor.y - scaled.y) / (Scissor.y - Vignette.y));
    if (scaled.x > Vignette.z) color = lerp(blur, color, (Scissor.z - scaled.x) / (Scissor.z - Vignette.z));
    if (scaled.y > Vignette.w) color = lerp(blur, color, (Scissor.w - scaled.y) / (Scissor.w - Vignette.w));
    return float4(color.rgb, 1);
#endif
}
