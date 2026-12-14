#define VERTICES 0
#define PACKED 1
#define URP_CASTER
#include "common/lc_target.hlsli"
#include "urp/shadow.hlsli"
#include "urp/point_shadow.hlsli"
#include "urp/vegetation.hlsli"

VK_BINDING(0, 2) Texture2D<float4> Atlas : register(t0, space2);
VK_BINDING(1, 2) SamplerState AtlasSampler : register(s1, space2);
#if STORAGE == PACKED
VK_BINDING(2, 2) Buffer<uint4> Vertices : register(t2, space2);
#endif

struct Caster {
    float4 position : SV_Position;
    VK_LOCATION(0) float2 uv : TEXCOORD0;
#ifdef URP_TRANSMISSION
    VK_LOCATION(1) nointerpolation uint material : TEXCOORD1;
    VK_LOCATION(2) nointerpolation float3 tint : TEXCOORD2;
    VK_LOCATION(3) float3 local : TEXCOORD3;
    VK_LOCATION(4) nointerpolation float incident : TEXCOORD4;
#else
    VK_LOCATION(1) nointerpolation uint cutout : TEXCOORD1;
#endif
};

[shader("vertex")]
Caster VSMain(
#if STORAGE == PACKED
    VK_LOCATION(0) int3 origin : TEXCOORD2,
    VK_LOCATION(1) uint flags : TEXCOORD3,
    VK_LOCATION(2) uint2 offsets : TEXCOORD4,
    uint vertex : SV_VertexID
#else
    VK_LOCATION(0) float3 position : POSITION,
    VK_LOCATION(1) float2 uv : TEXCOORD0,
    VK_LOCATION(2) int3 origin : TEXCOORD2,
    VK_LOCATION(3) uint flags : TEXCOORD3
#endif
) {
#if STORAGE == PACKED
    uint face = offsets.x + (vertex >> 2) * 2;
    uint4 b = Vertices.Load(face + 1);
    // All four vertices take the same branch. Clip the whole quad before
    // fetching its baked shape or sampling the depth and material atlases.
#ifdef URP_TRANSMISSION
    bool reject = urpInterior(b.z) || (b.z & 1023) == (URP_GLASS | 512) || ((flags & 4) && !urpFoliage(b.z & 255));
#else
    bool reject = (flags & 512) ? (b.z & 1023) != (URP_GLASS | 512)
                                : (flags & 12) == 4 && (ViewEffects & LC_COLORED_SHADOWS) && urpFoliage(b.z & 255);
#endif
    uint4 a = Vertices.Load(face);
#ifndef URP_TRANSMISSION
    [branch]
    if ((flags & 9) == 9 && (b.z & 0xf000))
        reject = reject || urpPointOwner(origin, a.x, PointEmitters[((flags >> 4) & 31) / 6].xyz);
#endif
    [branch]
    if (reject) {
        Caster clipped = (Caster)0;
        clipped.position = float4(0, 0, -1, 1);
        return clipped;
    }
    uint block = a.x;
    uint quad = offsets.y + b.y * 8 + (vertex & 3) * 2;
    float4 baked = asfloat(Vertices.Load(quad));
    float3 position = (float3((block >> uint3(0, 8, 16)) & 255) - 7) / 15 + baked.xyz;
    float2 uv = float2(baked.w, asfloat(Vertices.Load(quad + 1).x));
#endif
    float3 relative = position + (origin - CameraBlock) - CameraFraction;
#if STORAGE == PACKED
    if (flags & 4) {
        uint light = ((vertex & 2) ? b.x : a.w) >> ((vertex & 1) * 16);
        relative = urpBend(relative, b.z, baked.y, ((light >> 8) & 255) / 240.0, b.w);
    }
#endif
#if STORAGE == PACKED && defined(URP_TRANSMISSION)
    relative = urpWaterVertex(relative, b.z, vertex & 3);
#endif
    Caster output;
    float4 clip = flags & 8 ? urpPointClip(relative, (flags >> 4) & 31) : float4(urpShadowPosition(relative, flags & 3), 1);
    output.position = lcTargetClip(clip);
    output.uv = uv;
#ifdef URP_TRANSMISSION
    output.material = b.z;
    output.local = baked.xyz;
    output.incident = 1;
    [branch]
    if (urpSlab(b.z & 255)) {
        float3 normal = urpFaceNormal(Vertices.Load(offsets.y + b.y * 8 + 1).z);
        output.incident = saturate(abs(dot(normal, KeyDirectionStars.xyz)));
    }
    output.tint = float3((a.y >> uint3(8, 16, 24)) & 255) / 255;
#else
    output.cutout = flags & 4;
#endif
    return output;
}
