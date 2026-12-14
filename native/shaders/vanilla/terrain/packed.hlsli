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
#if defined(LUCIORA_URP) && !defined(LC_INTRINSIC) && PHASE == FORWARD && SURFACE < TRANSLUCENT
#define LC_RELIEF_DEPTH
#endif
#define MC_UNFOGGED
#include "common/mc_fog_oit.hlsli"
#include "common/mc_atlas.hlsli"
#ifdef LUCIORA_URP
#include "urp/material.hlsli"
#include "urp/vegetation.hlsli"
#include "urp/foliage_motion.hlsli"
#include "urp/waves.hlsli"
#if SURFACE >= TRANSLUCENT
#define URP_SCREEN_WATER
#endif
#if SHADED
#define URP_PACKED_SURFACE
#include "urp/surface.hlsli"
#endif
#endif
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
#ifdef LUCIORA_URP
    VK_LOCATION(7) nointerpolation uint material : TEXCOORD6;
    VK_LOCATION(4) float3 relative : TEXCOORD3;
#ifdef LC_INTRINSIC
    VK_LOCATION(8) nointerpolation float3 faceNormal : TEXCOORD7;
#else
    VK_LOCATION(8) nointerpolation uint3 normalAndExtents : TEXCOORD7;
#endif
#if SHADED
    VK_LOCATION(10) nointerpolation uint fluid : TEXCOORD9;
#if defined(LC_GEOMETRY) && SURFACE == CUTOUT
    VK_LOCATION(11) float3 bendDelta : TEXCOORD10;
#endif
#ifndef LC_INTRINSIC
    VK_LOCATION(9) nointerpolation uint4 rectangle : TEXCOORD8;
#endif
#endif
#endif
#if SHADED
    VK_LOCATION(3) float visibility : TEXCOORD2;
#ifdef LUCIORA_URP
    VK_LOCATION(5) float3 lightAO : TEXCOORD4;
    VK_LOCATION(6) float3 lightmap : TEXCOORD5;
#endif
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
    uint4 attributes = TerrainVertexBuffer.Load(quad + 1);
    output.base.uv = float2(baked.w, asfloat(attributes.x));
#ifdef LUCIORA_URP
    output.material = b.z;
#if SHADED
    output.fluid = b.w;
#endif
#ifdef LC_INTRINSIC
    output.faceNormal = urpFaceNormal(attributes.z);
#else
    output.normalAndExtents = uint3(attributes.z, 0, 0);
#if SHADED
    output.rectangle = 0;
#endif
    [branch]
    if (b.z & 0x30000) {
        uint first = quad - corner * 2 + 1;
        uint2 base = TerrainVertexBuffer.Load(first).zw;
#if SHADED
        uint2 normal = TerrainVertexBuffer.Load(first + 2).zw;
        uint2 specular = TerrainVertexBuffer.Load(first + 4).zw;
        output.normalAndExtents = uint3(base.x, normal.x, specular.x);
        output.rectangle = uint4(base.y, normal.y, specular.y, TerrainVertexBuffer.Load(first + 6).w);
#else
        output.normalAndExtents.x = base.x;
#endif
    }
#endif
#if SURFACE == CUTOUT
    uint cornerLight = (corner < 2 ? a.w : b.x) >> ((corner & 1) * 16);
    float sky = ((cornerLight >> 8) & 255) / 240.0;
    float3 bend = urpBendOffset(position, b.z, baked.y, sky, b.w, float3(WorldSeconds, KeyLightRain.w, Thunder), 0);
#ifdef LC_GEOMETRY
    output.bendDelta = 0;
    if ((ViewEffects & LC_WIND_MOTION) && PreviousSeconds >= 0 && urpFoliage(b.z & 255)) {
        float3 previous = urpBendOffset(position, b.z, baked.y, sky, b.w, float3(PreviousSeconds, PreviousStorm), PreviousOffset);
        output.bendDelta = previous - bend;
    }
#endif
    position += bend;
#elif SURFACE >= TRANSLUCENT
    position = urpWaterVertex(position, b.z, corner);
#endif
    output.relative = position;
    output.base.position = lcTargetClip(mul(ViewProj, float4(position, 1)));
#if SURFACE >= TRANSLUCENT
    // The analytic slab already accounts for both dielectric boundaries.
    // Preserve the authored inner decoration in the simple alpha path.
    if ((ViewEffects & LC_SSR) && urpInterior(b.z)) output.base.position = float4(0, 0, -1, 1);
#endif
#else
    // Keep the view and projection operations ordered. Reassociation moves narrow lines across pixel centers.
    precise float4 clip = mul(ProjMat, mul(TerrainViewMat, float4(position, 1)));
    output.base.position = lcTargetClip(clip);
#endif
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
    float4 lighting = Sampler2.SampleLevel(Sampler2State, clamp(bytesOf(light).xy / 255.0 + 0.03125, 0.03125, 0.96875), 0);
#ifdef LUCIORA_URP
    output.lightAO = float3(bytesOf(light).xy / 240.0, brightness);
    output.lightmap = lighting.rgb;
#endif
#endif
#ifdef LUCIORA_URP
    if (WorldEnvironment != 0) {
        float3 tint = faceColor.yzw;
#ifdef C_EXTENDED_TERRAIN_VERTEX_COLORS
        tint *= bytesOf(attributes.y).xyz / 255.0;
#endif
        output.base.color.rgb = srgb_to_linear(tint);
    }
#if SHADED
    else output.base.color *= lighting;
#endif
#elif SHADED
    output.base.color *= lighting;
#endif
#if SHADED
    output.base.fogDistance = float2(length(position), max(length(position.xz), abs(position.y)));
    output.visibility = lerp(1, ChunkVisibility, saturate((output.base.fogDistance.x - 16) / 16));
#endif
#if SURFACE == CUTOUT
    // Interpolate transparency so opaque corners stay exactly zero, including on perspective-correct lines.
    output.base.color.a = 1.0 - output.base.color.a;
#endif
    return output;
}

#ifdef LC_WATER_COVERAGE
#define PACKED_TARGET float
#else
#define PACKED_TARGET MC_PHASE_TARGET
#endif
[shader("pixel")]
PACKED_TARGET PSMain(TerrainPixel input
#ifdef LC_RELIEF_DEPTH
    , out float correctedDepth : SV_DepthLessEqual
#endif
#ifdef LC_GEOMETRY
    , out float4 shading : SV_Target1, out float4 baseReflectance : SV_Target2, out float4 surfaceDistance : SV_Target3
#endif
) MC_PHASE_SEMANTIC {
#if SURFACE == CUTOUT
    input.base.color.a = 1.0 - input.base.color.a;
#endif
#ifdef LC_GEOMETRY
    shading = baseReflectance = 0;
    surfaceDistance = 0;
#endif
    float2 uv = input.base.uv;
#ifdef LUCIORA_URP
#ifdef LC_INTRINSIC
    float3 faceNormal = input.faceNormal;
#else
    float3 faceNormal = urpFaceNormal(input.normalAndExtents.x);
#endif
#endif
#if defined(LUCIORA_URP) && SHADED && !defined(LC_INTRINSIC)
#ifdef LC_RELIEF_DEPTH
    const bool displace = true;
#else
    const bool displace = false;
#endif
    UrpRelief relief = urpRelief(input.material, input.rectangle, input.normalAndExtents.yz, input.relative, faceNormal, uv, float2(TextureSize), displace);
#if PHASE == FORWARD && SURFACE < TRANSLUCENT
    uv = relief.uv;
    correctedDepth = input.base.position.z;
    if (relief.depth > 0) {
        input.relative += urpSafeUnit(input.relative) * relief.depth;
        float4 projected = mul(ViewProj, float4(input.relative, 1));
        correctedDepth = min(correctedDepth, saturate(projected.z / projected.w));
    }
#endif
#endif
#ifdef LC_RELIEF_DEPTH
    // Height discontinuities change the ray hit, not the incident pixel footprint.
    float4 color = mcSampleAtlasGrad(Sampler0, Sampler0State, uv, 1.0 / float2(TextureSize), UseRgss == 1,
                                     ddx_fine(input.base.uv), ddy_fine(input.base.uv)) * input.base.color;
#else
    float4 color = mcSampleAtlas(Sampler0, Sampler0State, uv, 1.0 / float2(TextureSize), UseRgss == 1) * input.base.color;
#endif
#if SURFACE == CUTOUT
    if (color.a < 0.5) discard;
#elif SURFACE >= TRANSLUCENT
    if (color.a < 0.1) discard;
#ifdef LUCIORA_URP
    UrpBoundary boundary = (UrpBoundary)0;
    uint kind = input.material & 255;
    if (WorldEnvironment != 0 && (kind == URP_WATER || ((ViewEffects & LC_SSR) && urpSlab(kind)))) {
        float cosine = saturate(abs(dot(normalize(input.relative), normalize(faceNormal))));
        if (kind == URP_WATER) {
            if (urpAtInterface() && dot(input.relative, input.relative) < URP_PORT_RADIUS * URP_PORT_RADIUS) discard;
            boundary.opacity = urpWaterCoverage(color.a, cosine);
        }
        else boundary = urpBoundary(input.material, color, cosine);
        color.a = boundary.opacity;
    }
#endif
#endif
    int3 pixel = int3(input.base.position.xy, 0);
#if SURFACE == WATER
    if (input.base.position.z <= WaterMaskSampler.Load(pixel)) discard;
#endif
#ifdef LC_WATER_COVERAGE
    if ((input.material & 255) != URP_WATER) discard;
    return 1;
#else
#if SHADED
#ifdef LUCIORA_URP
    if (WorldEnvironment != 0) {
#if SURFACE >= TRANSLUCENT
        const bool translucent = true;
#else
        const bool translucent = false;
#endif
        color.rgb = urpTerrain(color.rgb, input.material, faceNormal, input.relative, input.lightAO.xy, input.lightmap,
                               input.lightAO.z, input.visibility, translucent, input.fluid, input.base.color.rgb
#ifndef LC_INTRINSIC
                               , relief
#endif
#ifdef URP_SCREEN_WATER
                               , boundary
#endif
#ifdef LC_GEOMETRY
                               , shading, baseReflectance, surfaceDistance.xy
#endif
        );
#ifdef LC_GEOMETRY
#ifdef LC_INTRINSIC
        color.a = urpPackCoverage(input.visibility, 1);
#else
        color.a = urpPackCoverage(input.visibility, relief.shadow);
#endif
#endif
#if defined(LC_GEOMETRY) && SURFACE == CUTOUT
        surfaceDistance.zw = urpPackBend(input.bendDelta);
#endif
        return mcFoggedFragment(input.base, color);
    }
#endif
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
#endif
}
