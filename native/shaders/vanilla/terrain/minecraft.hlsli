#include <core/platform.hlsli>
#define FORWARD 0
#define BOUNDS 1
#define TRANSMITTANCE 2
#define ACCUMULATE 3
#define SECTION 0
#define MULTIDRAW 1
#define SOLID 0
#define CUTOUT 1
#define TRANSLUCENT 2
#define SHADED (PHASE == FORWARD || PHASE == ACCUMULATE)
#include "common/mc_fog_oit.hlsli"
#include "common/mc_atlas.hlsli"
#include "common/mc_terrain_transform.hlsli"

VK_BINDING(5, 2) cbuffer TerrainUniform : register(b5, space2) {
    column_major float4x4 TerrainViewMat;
    int2 TextureSize;
};
VK_BINDING(6, 2) cbuffer Globals : register(b6, space2) {
    int3 CameraBlockPos : packoffset(c0);
    float3 CameraOffset : packoffset(c1);
    int UseRgss : packoffset(c2.w);
};
#if SOURCE == SECTION
VK_BINDING(7, 2) cbuffer ChunkSection : register(b7, space2) { int3 ChunkPosition; float ChunkVisibility; };
#endif
#if SHADED
VK_BINDING(8, 2) Texture2D<float4> Sampler2 : register(t8, space2);
VK_BINDING(9, 2) SamplerState Sampler2State : register(s9, space2);
#endif
struct TerrainVertex {
    VK_LOCATION(0) float3 position : TEXCOORD0;
    VK_LOCATION(1) float4 color : TEXCOORD1;
    VK_LOCATION(2) float2 uv : TEXCOORD2;
#if SHADED
    VK_LOCATION(3) int2 light : TEXCOORD3;
#endif
#if SOURCE == MULTIDRAW
    VK_LOCATION(4) int3 origin : TEXCOORD4;
#if SHADED
    VK_LOCATION(5) float visibility : TEXCOORD5;
#endif
#endif
};
struct TerrainPixel {
    Pixel base;
#if SHADED
    VK_LOCATION(3) float visibility : TEXCOORD2;
#endif
};

[shader("vertex")]
TerrainPixel VSMain(TerrainVertex input) {
    TerrainPixel output;
#if SOURCE == MULTIDRAW
    int3 chunk = input.origin;
#else
    int3 chunk = ChunkPosition;
#endif
    float3 position = input.position + (chunk - CameraBlockPos) + CameraOffset;
#ifndef __spirv__
    float4 viewPosition = mcTerrainMultiply(transpose(TerrainViewMat), float4(position, 1));
    output.base.position = mcTerrainMultiply(transpose(ProjMat), viewPosition);
    output.base.position.y = -output.base.position.y;
#else
    output.base.position = mul(ProjMat, mul(TerrainViewMat, float4(position, 1)));
#endif
    output.base.color = input.color;
    output.base.uv = input.uv;
#if SHADED
    output.base.color *= Sampler2.SampleLevel(Sampler2State, mcLightmapUV(input.light), 0);
    output.base.fogDistance = float2(length(position), max(length(position.xz), abs(position.y)));
#if SOURCE == MULTIDRAW
    float visible = input.visibility;
#else
    float visible = ChunkVisibility;
#endif
    output.visibility = lerp(1, visible, saturate((output.base.fogDistance.x - 16) / 16));
#endif
    return output;
}

[shader("pixel")]
MC_PHASE_TARGET PSMain(TerrainPixel input) MC_PHASE_SEMANTIC {
    float4 color = mcSampleAtlas(Sampler0, Sampler0State, input.base.uv, 1.0 / float2(TextureSize), UseRgss == 1) * input.base.color;
#if SHADED
    color = lerp(FogColor * float4(1, 1, 1, color.a), color, input.visibility);
#endif
#if SURFACE == CUTOUT
    if (color.a < 0.5) discard;
#elif SURFACE == TRANSLUCENT
    if (color.a < 0.1) discard;
#endif
    return mcFoggedFragment(input.base, color);
}
