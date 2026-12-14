#ifndef LUCIORA_URP_LABPBR
#define LUCIORA_URP_LABPBR
#include "urp/brdf.hlsli"
#include "urp/height_field.hlsli"

// The block atlas includes companion sprites through minecraft:directory. Load the exact base
// texel and reverse the SRGB view conversion before interpreting any quantized material codes.
int2 urpTexelPair(uint value) {
    return int2(value & 65535, value >> 16);
}

float4 urpChannels(int2 origin, int2 texel) {
    float4 value = Sampler0.Load(int3(origin + texel, 0));
    return round(float4(linear_to_srgb(value.rgb), value.a) * 255);
}

void urpSpecular(inout UrpSurface s, float4 codes, float wet) {
    float roughness = 1 - codes.r / 255;
    // urpGgx squares perceptual roughness once to get the distribution width.
    // LabPBR reserves 238..255 for generic metals. Only one internal
    // code is needed for them, leaving room for the intrinsic families.
    urpOptics(s, codes.g >= 238 ? 255 : uint(codes.g));
    float porosity = codes.b <= 64 ? codes.b / 64 : 0;
    s.transmission = saturate((codes.b - 65) / 190);
    s.albedo *= 1 - wet * porosity * .4;
    s.sheen = 0;
    s.coat = wet * (1 - porosity);
    s.roughness = max(.05, roughness * (1 - .65 * wet));
}

struct UrpRelief {
    float3 normal;
    float2 uv;
    float depth;
    float shadow;
    float ao;
    float variance;
    float4 specular;
};

// A color mip chain cannot represent metal IDs, the emissive sentinel or
// DirectX normal vectors. Integrate those channels in the projected footprint.
static const float2 URP_TAPS[4] = {
    float2(.125, .375), float2(-.125, -.375), float2(.375, -.125), float2(-.375, .125)
};

float4 urpMapTap(int2 mapOrigin, int2 extent, float2 local) {
    return urpChannels(mapOrigin, clamp(int2(local * extent), 0, extent - 1));
}

float4 urpNormalTap(int2 mapOrigin, int2 extent, float2 local) {
    float3 data = urpMapTap(mapOrigin, extent, local).xyz * (1.0 / 255);
    float2 xy = data.xy * 2 - 1;
    float3 n = float3(xy, sqrt(saturate(1 - dot(xy, xy))));
    return float4(urpSafeUnit(n), data.z);
}

float4 urpNormalFootprint(int2 mapOrigin, int2 extent, float2 local, float2 du, float2 dv) {
    if (max(length(du * extent), length(dv * extent)) < 1)
        return urpNormalTap(mapOrigin, extent, local);
    float4 sum = 0;
    [unroll]
    for (int i = 0; i < 4; ++i)
        sum += urpNormalTap(mapOrigin, extent, local + URP_TAPS[i].x * du + URP_TAPS[i].y * dv);
    return sum * .25;
}

float4 urpSpecularFootprint(int2 mapOrigin, int2 extent, float2 local, float2 du, float2 dv) {
    if (max(length(du * extent), length(dv * extent)) < 1)
        return urpMapTap(mapOrigin, extent, local);
    float width = 0, emission = 0;
    float2 dielectric = 0, pores = 0, scatter = 0;
    uint4 conductors = 0;
    [unroll]
    for (int i = 0; i < 4; ++i) {
        float4 tap = urpMapTap(mapOrigin, extent, local + URP_TAPS[i].x * du + URP_TAPS[i].y * dv);
        width += (255 - tap.r) * (255 - tap.r);
        if (tap.g < 230) dielectric += float2(tap.g, 1);
        else conductors[i] = uint(tap.g);
        if (tap.b <= 64) pores += float2(tap.b, 1);
        else scatter += float2(tap.b, 1);
        emission += tap.a < 255 ? tap.a : 0;
    }
    uint conductor = 0, votes = 0;
    [unroll]
    for (int j = 0; j < 4; ++j) {
        uint count = uint(dot(float4(conductors == conductors[j]), 1));
        if (conductors[j] && count > votes) {
            votes = count;
            conductor = conductors[j];
        }
    }
    float green = dielectric.y >= 2 ? round(dielectric.x / max(1, dielectric.y)) : conductor;
    float blue = pores.y >= 2 ? pores.x / max(1, pores.y) : scatter.x / max(1, scatter.y);
    return float4(255 - sqrt(.25 * width), green, blue, .25 * emission);
}

// The Jacobian is evaluated before any divergent tracing. dP/du and dP/dv retain the
// texture scale, rotation and handedness of the baked model, including mirrored faces.
UrpRelief urpRelief(uint material, uint4 rect, uint2 mapSizes, float3 position, float3 normal, float2 uv, float2 atlasSize, bool displace) {
    UrpRelief result;
    result.normal = normal;
    result.uv = uv;
    result.depth = 0;
    result.ao = result.shadow = 1;
    result.specular = 0;
    result.variance = 0;
    float3 dx = ddx_fine(position), dy = ddy_fine(position);
    float2 ux = ddx_fine(uv) * atlasSize, uy = ddy_fine(uv) * atlasSize;
    float det = ux.x * uy.y - ux.y * uy.x;
    [branch]
    if (!(material & 0x30000) || abs(det) < 1e-10) return result;
    int2 origin = urpTexelPair(rect.x);
    int2 extent = urpTexelPair(rect.w);
    float2 local = (uv * atlasSize - origin) / extent;
    float scale = min(1, ViewportRect.x * OutputRect.z);
    float2 du = scale * ux / extent, dv = scale * uy / extent;
    float3 tu = (dx * uy.y - dy * ux.y) * (extent.x / det);
    float3 tv = (dy * ux.x - dx * uy.x) * (extent.y / det);
    float3 tangent = urpSafeUnit(tu);
    float3 bitangent = urpSafeUnit(tv - tangent * dot(tangent, tv));
    float3 v = urpSafeUnit(-position);
    float nv = dot(normal, v);
    if (nv < 0) normal = -normal;
    [branch]
    if (material & 0x10000) {
        int2 normalMap = urpTexelPair(rect.y);
        int2 normalSize = urpTexelPair(mapSizes.x);
        float2 size = max(float2(length(tu), length(tv)), .0001);
        float height = displace ? .25 * min(size.x, size.y) * (1 - smoothstep(10, 24, length(position))) : 0;
        height *= 1 - smoothstep(1, 3, max(length(du * normalSize), length(dv * normalSize)));
        // Use the dual basis for displacements on sheared model UVs.
        float span = max(.0001, dot(tv, bitangent));
        float3 uGradient = (tangent - bitangent * (dot(tv, tangent) / span)) / size.x;
        float3 vGradient = bitangent / span;
        if (height > 0) {
            float distance = height / max(.01, abs(nv));
            float2 slope = -float2(dot(v, uGradient), dot(v, vGradient)) * distance;
            float hit = urpHeightHit(Sampler0, normalMap, normalSize, local, slope);
            result.depth = hit * distance;
            float3 l = KeyDirectionStars.xyz;
            float nl = saturate(dot(l, normal));
            if (nl > 0 && hit > 0) {
                float2 rise = float2(dot(l, uGradient), dot(l, vGradient)) * (height / max(.001, nl));
                result.shadow = urpHeightVisibility(Sampler0, normalMap, normalSize, local, rise, hit, nl);
            }
        }
        float4 average = urpNormalFootprint(normalMap, normalSize, local, du, dv);
        result.variance = saturate(1 - dot(average.xyz, average.xyz));
        result.normal = urpSafeUnit(tangent * average.x + bitangent * average.y + normal * max(.0001, average.z));
        result.ao = average.w;
        result.uv = (origin + clamp(local * extent, .5, extent - .5)) / atlasSize;
    }
    if (material & 0x20000)
        result.specular = urpSpecularFootprint(urpTexelPair(rect.z), urpTexelPair(mapSizes.y), local, du, dv);
    return result;
}
#endif
