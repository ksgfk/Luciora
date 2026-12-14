#pragma radray_keyword_group GEOMETRY "IMMEDIATE" "INSTANCED"
#pragma radray_keyword_group STYLE "ARMOR" "ARMOR_GLINT" "BANNER" "TWO_SIDED" "CUTOUT" "SOLID" "SOLID_GLINT"
#include <core/platform.hlsli>

#define LUCIORA_URP
#define INSTANCED 1
#define IMMEDIATE 0
#define ARMOR_GLINT 2
#define SOLID_GLINT 11
#include "common/mc_transforms.hlsli"
#if GEOMETRY == INSTANCED
#include "urp/parts.hlsli"
#endif

struct PartVertex {
    VK_LOCATION(0) float3 position : TEXCOORD0;
#if GEOMETRY == INSTANCED
    VK_LOCATION(3) float4 row0 : TEXCOORD3;
    VK_LOCATION(4) float4 row1 : TEXCOORD4;
    VK_LOCATION(5) float4 row2 : TEXCOORD5;
    VK_LOCATION(12) uint2 part : TEXCOORD12;
#endif
};

struct VelocityPixel {
    float4 position : SV_Position;
    VK_LOCATION(0) float3 previous : TEXCOORD0;
    VK_LOCATION(1) nointerpolation float reactive : TEXCOORD1;
};

[shader("vertex")]
VelocityPixel VSMain(PartVertex input) {
    VelocityPixel output;
    output.reactive = 1;
    output.previous = 0;
#if GEOMETRY == INSTANCED
    float4 v = float4(input.position, 1);
    float3 p = float3(dot(input.row0, v), dot(input.row1, v), dot(input.row2, v));
    if ((input.part.y & 1) && urpPartValid(input.part)) {
        UrpPart part = UrpParts[input.part.x - 1];
        // Each stored pose is already relative to that frame's double-precision camera.
        output.previous = float3(dot(part.previousX, v), dot(part.previousY, v), dot(part.previousZ, v));
#if STYLE == ARMOR_GLINT || STYLE == SOLID_GLINT
        output.reactive = .46;
#else
        output.reactive = 0;
#endif
    }
#else
    float3 p = input.position;
#endif
    output.position = mcClipPosition(p);
    return output;
}

[shader("pixel")]
float4 PSMain(VelocityPixel input) : SV_Target0 {
    float4 clip = mul(PrevViewProj, float4(input.previous, 1));
    if (clip.w <= 0 || input.reactive == 1) return float4(0, 0, 0, 1);
    float2 previous = .5 + .5 * clip.xy / clip.w;
    float2 current = (input.position.xy - JitterOffset) * ViewportRect.zw;
    return float4(previous - current, min(1024, length(input.previous)), input.reactive);
}
