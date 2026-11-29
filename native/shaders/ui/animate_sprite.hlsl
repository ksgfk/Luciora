#include <core/platform.hlsli>
#pragma radray_keyword_group ANIMATION "BLIT" "INTERPOLATE"
#define BLIT 0
#define INTERPOLATE 1

VK_BINDING(0, 2) cbuffer SpriteAnimationInfo : register(b0, space2) {
    column_major float4x4 ProjectionMatrix;
    column_major float4x4 SpriteMatrix;
    float2 Padding;
    int MipMapLevel;
};
#ifndef __spirv__
cbuffer RnDrawBases : register(b1, space3) { int RnFirstVertex; uint RnFirstInstance; };
#endif
#if ANIMATION == BLIT
VK_BINDING(1, 2) Texture2D<float4> Sprite : register(t1, space2);
VK_BINDING(2, 2) SamplerState SpriteState : register(s2, space2);
#else
VK_BINDING(3, 2) Texture2D<float4> CurrentSprite : register(t3, space2);
VK_BINDING(4, 2) SamplerState CurrentSpriteState : register(s4, space2);
VK_BINDING(5, 2) Texture2D<float4> NextSprite : register(t5, space2);
VK_BINDING(6, 2) SamplerState NextSpriteState : register(s6, space2);
#endif

struct SpritePixel {
    float4 position : SV_Position;
    VK_LOCATION(0) float2 uv : TEXCOORD0;
#if ANIMATION == INTERPOLATE
    VK_LOCATION(1) float progress : TEXCOORD1;
#endif
};

[shader("vertex")]
SpritePixel VSMain(uint vertex : SV_VertexID) {
#ifndef __spirv__
    vertex += uint(RnFirstVertex);
#endif
    static const float2 corners[6] = {float2(0, 0), float2(1, 0), float2(0, 1), float2(0, 1), float2(1, 0), float2(1, 1)};
    float2 uv = corners[vertex & 7];
    SpritePixel output;
    output.position = mul(ProjectionMatrix, mul(SpriteMatrix, float4(uv, 0, 1)));
#ifndef __spirv__
    output.position.y = -output.position.y;
#endif
    output.uv = uv + Padding * (uv * 2 - 1);
#if ANIMATION == INTERPOLATE
    output.progress = float(int(vertex) >> 3) / 1000.0;
#endif
    return output;
}

[shader("pixel")]
float4 PSMain(SpritePixel input) : SV_Target0 {
#if ANIMATION == BLIT
    return Sprite.SampleLevel(SpriteState, input.uv, MipMapLevel);
#else
    float4 current = CurrentSprite.SampleLevel(CurrentSpriteState, input.uv, MipMapLevel);
    float4 next = NextSprite.SampleLevel(NextSpriteState, input.uv, MipMapLevel);
    return lerp(current, next, input.progress);
#endif
}
