#include <core/platform.hlsli>
#ifndef RAYNIUM_PER_VIEW_HLSLI
#define RAYNIUM_PER_VIEW_HLSLI
static const uint RN_WORLD_SKY = 1u;
static const uint RN_WORLD_OIT = 2u;
static const uint RN_WORLD_WATER_MASK = 4u;
static const uint RN_WORLD_OUTLINE = 8u;
static const uint RN_WORLD_GIZMO_DEPTH = 16u;
static const uint RN_WORLD_CLOUDS = 32u;
static const uint RN_WORLD_WIREFRAME = 64u;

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
};
#endif
