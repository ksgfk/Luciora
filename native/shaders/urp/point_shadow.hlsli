#ifndef LUCIORA_URP_POINT_SHADOW
#define LUCIORA_URP_POINT_SHADOW
#include "common/per_view.hlsli"

// Consecutive cube faces are +X, -X, +Y, -Y, +Z, -Z. Both sides use the
// same cyclic swizzle. The near plane is independent of the emitter shape.
static const float URP_POINT_NEAR = .14;
float3 urpPointFace(float3 ray, uint face) {
    uint axis = face >> 1;
    return float3(ray[(axis + 1) % 3], ray[(axis + 2) % 3], (face & 1) ? -ray[axis] : ray[axis]);
}

// A closed luminous mesh, including the back faces of a lantern, cannot
// occlude its own light. Keep both positions in the section's integer
// frame so that crossing the world border's outer chunks loses no bits.
bool urpPointOwner(int3 section, uint packed, float3 source) {
    int3 voxel = int3((packed.xxx >> uint3(0, 8, 16)) & 255) / 15;
    int3 emitter = int3(floor(source + CameraFraction));
    return all(section - CameraBlock + min(15, voxel) == emitter);
}

#ifdef URP_CASTER
float4 urpPointClip(float3 p, uint slot) {
    float3 q = urpPointFace(p - PointEmitters[slot / 6].xyz, slot % 6);
    return float4(q.xy, URP_POINT_NEAR, q.z);
}
#else
#include "urp/world_volume.hlsli"
VK_BINDING(10, 0) Texture2D<float> UrpPointShadows : register(t10, space0);

float urpAtlasVisibility(uint slot, float3 ray, float3 normal) {
    uint width, height;
    UrpPointShadows.GetDimensions(width, height);
    int size = int(width / 6);
    if (size < 2) return 1;
    float texel = 2 * max(abs(ray.x), max(abs(ray.y), abs(ray.z))) / size;
    float3 biased = ray + normal * texel;
    float3 a = abs(biased);
    uint axis = (a.x >= a.y && a.x >= a.z) ? 0 : a.y > a.z ? 1 : 2;
    uint face = 2 * axis + uint(biased[axis] < 0);
    float3 q = urpPointFace(biased, face);
    if (q.z <= URP_POINT_NEAR) return 1;
    float2 uv = (.5 + .5 * q.xy / q.z) * size - .5;
    int2 origin = int2(face, slot - 1) * size;
    float2 f = frac(uv);
    float visibility = 0;
    [unroll]
    for (int j = 0; j < 4; ++j) {
        int2 delta = int2(j & 1, j >> 1);
        int2 pixel = clamp(int2(floor(uv)) + delta, 0, size - 1);
        float2 weight = lerp(1 - f, f, delta);
        float z = UrpPointShadows.Load(int3(origin + pixel, 0));
        visibility += weight.x * weight.y * step(z * (q.z - texel), URP_POINT_NEAR);
    }
    return visibility;
}

float3 urpPointVisibility(uint id, float3 p, float3 towardLight, float3 normal, float3 exterior = 0) {
    uint slot = 0;
    [unroll]
    for (uint i = 0; i < 4; ++i)
        if (PointEmitters[i].w == float(id + 1)) slot = i + 1;
    float visibility = 1;
    if (slot) {
        visibility = urpAtlasVisibility(slot, -towardLight, normal);
        if (!visibility || (!(ViewEffects & (LC_WATER_COLUMNS | LC_LIGHT_GEOMETRY)) && !any(exterior))) return visibility;
    }
    return visibility * urpLightPath(p + normal * .012, p + towardLight, !slot, exterior);
}
#endif
#endif
