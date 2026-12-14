#include <core/platform.hlsli>
#define URP_CASTER
#include "common/mc_transforms.hlsli"
#include "urp/shadow.hlsli"
#include "urp/point_shadow.hlsli"

struct CasterProjection {
    uint4 data;
};
VK_PUSH_CONSTANT ConstantBuffer<CasterProjection> Project : register(b6);

VK_BINDING(3, 2) Texture2D<float4> Sampler0 : register(t3, space2);
VK_BINDING(4, 2) SamplerState Sampler0State : register(s4, space2);

#if defined(URP_ENTITY) && GEOMETRY == INSTANCED
#include "urp/parts.hlsli"
#endif

struct ActorVertex {
#if defined(URP_ENTITY) && GEOMETRY == INSTANCED
    VK_LOCATION(12) uint2 part : TEXCOORD12;
    VK_LOCATION(0) float3 local : TEXCOORD0;
    VK_LOCATION(1) float2 uv : TEXCOORD1;
    VK_LOCATION(3) float4 row0 : TEXCOORD3;
    VK_LOCATION(4) float4 row1 : TEXCOORD4;
    VK_LOCATION(5) float4 row2 : TEXCOORD5;
    VK_LOCATION(6) float4 color : TEXCOORD6;
#else
    VK_LOCATION(0) float3 position : TEXCOORD0;
    VK_LOCATION(1) float4 color : TEXCOORD1;
    VK_LOCATION(2) float2 uv : TEXCOORD2;
#endif
};

struct ShadowPixel {
    float4 position : SV_Position;
    VK_LOCATION(0) float2 uv : TEXCOORD0;
    VK_LOCATION(1) float opacity : TEXCOORD1;
};

[shader("vertex")]
ShadowPixel VSMain(ActorVertex input) {
#if defined(URP_ENTITY) && GEOMETRY == INSTANCED
    float4 vertex = float4(input.local, 1);
    float3 position = float3(dot(input.row0, vertex), dot(input.row1, vertex), dot(input.row2, vertex));
#elif defined(URP_ENTITY)
    float3 position = input.position;
#else
    float3 position = input.position + ModelOffset;
#endif
    float3 relative = mul(InvViewRotation, mul(ModelViewMat, float4(position, 1))).xyz;
    ShadowPixel output;
    float4 clip = Project.data.y ? urpPointClip(relative, Project.data.x) : float4(urpShadowPosition(relative, Project.data.x), 1);
    output.position = lcTargetClip(clip);
#if defined(URP_ENTITY) && GEOMETRY == INSTANCED
    output.uv = urpPartUV(input.part, input.uv);
#else
    output.uv = input.uv;
#endif
    output.opacity = input.color.a * ColorModulator.a;
    return output;
}

[shader("pixel")]
void PSMain(ShadowPixel input) {
    if (input.opacity * Sampler0.SampleLevel(Sampler0State, input.uv, 0).a < .36) discard;
}
