#include <core/platform.hlsli>
#ifndef LUCIORA_PER_VIEW_HLSLI
#define LUCIORA_PER_VIEW_HLSLI
static const uint LC_WORLD_SKY = 1u;
static const uint LC_WORLD_OIT = 2u;
static const uint LC_WORLD_WATER_MASK = 4u;
static const uint LC_WORLD_OUTLINE = 8u;
static const uint LC_WORLD_GIZMO_DEPTH = 16u;
static const uint LC_WORLD_CLOUDS = 32u;
static const uint LC_WORLD_WIREFRAME = 64u;

VK_BINDING(0, 0) cbuffer PerView : register(b0, space0) {
    column_major float4x4 Proj;
    column_major float4x4 ViewRotation;
    column_major float4x4 InvViewRotation;
    int3 CameraBlock;
    uint WorldFlags;
    float3 CameraFraction;
    float CameraPartialTick;
    float4 WorldFogColor;
    float4 WorldFogDistances;
    float4 ClearFogColor;
    float4 SunMoonStarAnglesRainBrightness;
    float4 CloudHeightWeatherStarBorder;
    float4 RelativeWorldBorder;
    uint4 CloudColorBorderTintCloudRangeWeatherRadius;
    float4 SkyColorEndFlash;
    float WorldSkyFogEnd, WorldCloudFogEnd;
    float2 FogPadding;
    column_major float4x4 UnjitteredProjection;
    column_major float4x4 InvProjection;
    column_major float4x4 ViewProj;
    column_major float4x4 InvViewProj;
    column_major float4x4 PrevViewProj;
    float4 ViewportRect;
    float4 OutputRect;
    float4 JitterOffset;
    uint FrameIndex;
    uint3 PerViewPadding;
};
VK_BINDING(1, 0) SamplerState LinearClampSampler : register(s1, space0);
VK_BINDING(2, 0) SamplerState NearestClampSampler : register(s2, space0);
VK_BINDING(3, 0) SamplerState LightmapSampler : register(s3, space0);
#endif
