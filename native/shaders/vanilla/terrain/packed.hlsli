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
#define WATER 3
#define PLAIN 0
#define CLOUD_FLAG 1
#define SKY 2
#define CLOUDS 3
#define SHADED (PHASE == FORWARD || PHASE == ACCUMULATE)
#define MC_UNFOGGED
#include "common/mc_fog_oit.hlsli"
#include "common/mc_atlas.hlsli"
#ifdef LC_PACKED_RESIDENT
#include "common/terrain_parameters.hlsli"
VK_BINDING(10, 2) Buffer<uint4> LcPackedTerrain : register(t10, space2);
#define TerrainVertexBuffer LcPackedTerrain
#else
LC_DECLARE_DRAW_BASES
VK_BINDING(10, 2) Buffer<uint4> TerrainVertexBuffer : register(t10, space2);
#endif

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
VK_BINDING(7, 2) cbuffer ChunkSection : register(b7, space2) {
    int3 ChunkPosition;
    float ChunkVisibility;
    int2 BufferStartOffsets;
};
#endif
#if SHADED
VK_BINDING(8, 2) Texture2D<float4> Sampler2 : register(t8, space2);
VK_BINDING(9, 2) SamplerState Sampler2State : register(s9, space2);
#endif
#if FOG_MODE >= SKY
VK_BINDING(11, 2) Texture2D<float4> SkySampler : register(t11, space2);
#endif
#if FOG_MODE == CLOUDS
VK_BINDING(12, 2) Texture2D<float4> CloudsSampler : register(t12, space2);
VK_BINDING(13, 2) Texture2D<float> CloudsDepthSampler : register(t13, space2);
#endif
#if SURFACE == WATER
VK_BINDING(14, 2) Texture2D<float> WaterMaskSampler : register(t14, space2);
#endif

struct TerrainPixel {
    Pixel base;
#if SHADED
    VK_LOCATION(3) float visibility : TEXCOORD2;
#endif
};

uint4 bytesOf(uint value) {
    return (value >> uint4(0, 8, 16, 24)) & 255;
}

[shader("vertex")]
TerrainPixel VSMain(
#if SOURCE == MULTIDRAW
    VK_LOCATION(0) int3 ChunkPosition : TEXCOORD0,
#if SHADED
#ifdef LC_PACKED_RESIDENT
    VK_LOCATION(1) uint fadeStart : TEXCOORD1,
#else
    VK_LOCATION(1) float ChunkVisibility : TEXCOORD1,
#endif
#endif
    VK_LOCATION(2) int2 BufferStartOffsets : TEXCOORD2,
#endif
    uint vertex : SV_VertexID) {
#ifdef LC_PACKED_RESIDENT
#if SHADED
    uint now = TerrainFade.x;
    float ChunkVisibility = fadeStart == 0 || now == 0 || TerrainFade.y == 0 ? 1 :
        saturate((max(now, fadeStart) - fadeStart) * asfloat(TerrainFade.z));
#endif
#else
    vertex = lcApplyVertexBase(vertex);
#endif
    uint corner = vertex & 3;
    uint face = BufferStartOffsets.x + (vertex >> 2) * 2;
    uint4 a = TerrainVertexBuffer.Load(face);
    uint4 b = TerrainVertexBuffer.Load(face + 1);
    uint quad = BufferStartOffsets.y + b.y * 8 + corner * 2;
    float4 baked = asfloat(TerrainVertexBuffer.Load(quad));
    float3 position = (float3(bytesOf(a.x).xyz) - 7) / 15 + baked.xyz;
#ifdef LUCIORA_URP
    position += (ChunkPosition - CameraBlock) - CameraFraction;
#else
    position += (ChunkPosition - CameraBlockPos) + CameraOffset;
#endif
    TerrainPixel output;
#ifdef LUCIORA_URP
    output.base.position = lcTargetClip(mul(ViewProj, float4(position, 1)));
#else
    // Keep the view and projection operations ordered. Reassociation moves narrow lines across pixel centers.
    precise float4 clip = mul(ProjMat, mul(TerrainViewMat, float4(position, 1)));
    output.base.position = lcTargetClip(clip);
#endif
    uint4 attributes = TerrainVertexBuffer.Load(quad + 1);
    output.base.uv = float2(baked.w, asfloat(attributes.x));
    float brightness = bytesOf(a.z)[corner] / 255.0;
    float4 faceColor = bytesOf(a.y) / 255.0;
#ifdef C_EXTENDED_TERRAIN_VERTEX_COLORS
    float4 color = float4(faceColor.yzw * brightness, faceColor.x) * (bytesOf(attributes.y) / 255.0);
#else
    float4 color = float4(faceColor.yzw * brightness, 1);
#endif
    output.base.color = mcWorldColor(color);
#if SHADED
    uint light = (corner < 2 ? a.w : b.x) >> ((corner & 1) * 16);
    output.base.color *= Sampler2.SampleLevel(Sampler2State, clamp(bytesOf(light).xy / 255.0 + 0.03125, 0.03125, 0.96875), 0);
    output.base.fogDistance = float2(length(position), max(length(position.xz), abs(position.y)));
    output.visibility = lerp(1, ChunkVisibility, saturate((output.base.fogDistance.x - 16) / 16));
#endif
    return output;
}

[shader("pixel")]
MC_PHASE_TARGET PSMain(TerrainPixel input) MC_PHASE_SEMANTIC {
    float4 color = mcSampleAtlas(Sampler0, Sampler0State, input.base.uv, 1.0 / float2(TextureSize), UseRgss == 1) * input.base.color;
#if SURFACE == CUTOUT
    if (color.a < 0.5) discard;
#elif SURFACE >= TRANSLUCENT
    if (color.a < 0.1) discard;
#endif
    int3 pixel = int3(input.base.position.xy, 0);
#if SURFACE == WATER
    if (input.base.position.z <= WaterMaskSampler.Load(pixel)) discard;
#endif
#if SHADED
    float environment = linearFogValue(input.base.fogDistance.x, FogDistances.x, FogDistances.y);
    float distanceFog = linearFogValue(input.base.fogDistance.y, FogDistances.z, FogDistances.w);
    float backgroundWeight = max(smoothstep(0.9, 1, environment), distanceFog);
    float3 background = FogColor.rgb;
#if FOG_MODE >= SKY
    if (backgroundWeight > 0 || input.visibility < 1) {
#ifdef LUCIORA_URP
        pixel = int3(input.base.position.xy * ViewportRect.zw * OutputRect.xy, 0);
#endif
        background = mcWorldColor(SkySampler.Load(pixel)).rgb;
#if FOG_MODE == CLOUDS
        float4 cloud = CloudsSampler.Load(pixel);
        background = lerp(background, mcWorldColor(cloud / (cloud.a > 0 ? cloud.a : 1)).rgb,
                          cloud.a * step(CloudsDepthSampler.Load(pixel), input.base.position.z));
#endif
    }
#endif
    float3 target = lerp(FogColor.rgb, background, backgroundWeight);
    color.rgb = lerp(background, lerp(color.rgb, target, max(environment, distanceFog)), input.visibility);
#endif
    return mcFoggedFragment(input.base, color);
}
