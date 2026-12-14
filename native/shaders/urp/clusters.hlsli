#ifndef LUCIORA_URP_CLUSTERS
#define LUCIORA_URP_CLUSTERS
#include "common/per_view.hlsli"

// Matches lc_world_light. Camera-relative positions keep sub-block offsets at the world border.
struct UrpLight {
    float3 position;
    float radius;
    uint tint;
    float intensity;
    uint flags;
    float phase;
};
VK_BINDING(8, 0) StructuredBuffer<UrpLight> UrpLights : register(t8, space0);

static const uint URP_CLUSTER_SLICES = 24;
uint urpClusterZ(float z) {
    return uint(clamp(floor(2 * log2(max(.25, z))) + 4, 0, URP_CLUSTER_SLICES - 1));
}

uint urpLightWords() { return (LightCount + 31) >> 5; }
uint urpLightPages() { return (urpLightWords() + 31) >> 5; }
uint urpCellStart(uint cell) { return cell * (urpLightWords() + urpLightPages()); }

uint urpClusterCell(uint2 xy, uint z) {
    return (z * ClusterHeight + xy.y) * ClusterWidth + xy.x;
}

#ifndef URP_BUILD_CLUSTERS
VK_BINDING(9, 0) StructuredBuffer<uint> UrpLightGrid : register(t9, space0);

// Two levels of occupancy bits keep traversal proportional to the number of populated
// words. Neither the order of GPU atomics nor a fixed light list capacity affects shading.
struct UrpLightCursor {
    uint cell;
    uint page;
    uint words;
    uint start;
    uint bits;
};

UrpLightCursor urpLightsAt(float3 p, bool hand) {
    float4 clip = mul(ViewProj, float4(p, 1));
    uint2 size = uint2(ClusterWidth, ClusterHeight);
    uint2 tile = min(size - 1, uint2(saturate(.5 + .5 * clip.xy / max(clip.w, .001)) * size));
    uint cell = hand ? ClusterWidth * ClusterHeight * URP_CLUSTER_SLICES : urpClusterCell(tile, urpClusterZ(clip.w));
    UrpLightCursor cursor = {urpCellStart(cell), 0, 0, 0, 0};
    return cursor;
}

bool urpNextLight(inout UrpLightCursor cursor, out uint id) {
    id = 0;
    [loop]
    while (cursor.bits == 0) {
        [loop]
        while (cursor.words == 0) {
            if (cursor.page >= urpLightPages()) return false;
            cursor.words = UrpLightGrid[cursor.cell + cursor.page++];
        }
        uint word = (cursor.page - 1) * 32 + firstbitlow(cursor.words);
        cursor.words &= cursor.words - 1;
        cursor.start = word * 32;
        cursor.bits = UrpLightGrid[cursor.cell + urpLightPages() + word];
    }
    id = cursor.start + firstbitlow(cursor.bits);
    cursor.bits &= cursor.bits - 1;
    return id < LightCount;
}

float3 urpDiskNormal(uint face) {
    float3 n = 0;
    n[face >> 1] = (face & 1) ? -1 : 1;
    return n;
}

// Integrate the vector solid angle of a uniformly radiating disk. For a
// receiving hemisphere containing the full disk, the dot with its normal
// gives the exact diffuse irradiance. Intersect the mean direction with
// the disk plane to obtain the visibility ray used by all light consumers.
float3 urpDiskVector(inout UrpLight source, float3 d, uint face) {
    float3 normal = urpDiskNormal(face);
    float h = -dot(normal, d);
    if (h <= 0) {
        source.intensity = source.radius = 0;
        return normal;
    }
    float3 tangent = d + normal * h;
    float a2 = dot(tangent, tangent);
    float r2 = source.phase * source.phase;
    float delta = h * h + r2 - a2;
    float s = sqrt(delta * delta + 4 * a2 * h * h);
    // Rationalize the difference near grazing incidence outside the rim.
    float z = delta < 0 ? (2 * a2 * h * h) / (s - delta) : .5 * (delta + s);
    float3 integral = h * tangent - z * normal;
    float3 ray = integral * (h / max(1e-16, z));
    source.radius -= source.phase;
    source.intensity *= (.25 + dot(ray, ray)) * length(integral) / max(1e-16, s * (a2 + z));
    return ray;
}

// Bits 12..31 hold an octahedral axis as two signed ten-bit values.
// Preserve exact cardinal directions, including the negative Z fold.
float3 urpBeamAxis(uint flags) {
    int2 packed = int2(flags << 10, flags) >> 22;
    float2 xy = float2(packed) / 511;
    float3 axis = float3(xy, 1 - dot(abs(xy), 1));
    axis.xy -= (1 - 2 * float2(axis.xy < 0)) * saturate(-axis.z);
    return normalize(axis);
}

// Integrate the same finite-range kernel as a point light along the segment.
// For q = r^2/R^2 and e = .25/R^2 divide (1-q^2)^2 by (q+e). Integrate
// the remainder by a single atan2 and the cubic by its exact moments on
// [-1,1]. Clipping to the sphere first keeps every moment bounded.
float urpBeamIntegral(float radial2, float along, float extent, float radius) {
    float limit = sqrt(max(0, radius * radius - radial2));
    float lo = max(-limit, along - extent), hi = min(limit, along + extent);
    if (lo >= hi) return 0;
    float inv = rcp(radius * radius);
    float t = .5 * (hi + lo), h = .5 * (hi - lo);
    float a = (radial2 + t * t) * inv, b = 2 * h * t * inv, c = h * h * inv;
    float m1 = a + c / 3;
    float m2 = a * a + (b * b + 2 * a * c) / 3 + c * c / 5;
    float m3 = a * (a * a + a * c + b * b) + .6 * c * (a * c + b * b) + c * c * c / 7;
    float e = .25 * inv, rem = 1 - e * e;
    float radial = sqrt(radial2 + .25);
    float angle = atan2((hi - lo) * radial, radial2 + .25 + lo * hi);
    float poly = m3 - 2 * m1 + e * (2 - m2 + e * (m1 - e));
    return max(0, rem * rem * angle / radial + (hi - lo) * inv * poly);
}

// Cluster bounds enclose the complete line. Use the closest point for
// visibility, and apply the distance window inside the integral so the
// radiant flux does not depend on how a column is split for clustering.
float3 urpLightVector(inout UrpLight source, float3 p) {
    float3 d = source.position - p;
    if (dot(d, d) >= source.radius * source.radius) return d;
    uint disk = (source.flags >> 7) & 7;
    if (disk) return urpDiskVector(source, d, disk - 1);
    if (source.flags & 32) {
        float3 axis = (source.flags & 2048) ? urpBeamAxis(source.flags) : float3(0, 1, 0);
        float along = dot(d, axis);
        float3 perpendicular = d - along * axis;
        float extent = source.phase;
        d -= clamp(along, -extent, extent) * axis;
        source.radius -= extent;
        source.intensity *= urpBeamIntegral(dot(perpendicular, perpendicular), along, extent, source.radius);
    }
    return d;
}

float3 urpLightRadiance(UrpLight source, float r2) {
    float3 tint = float3((source.tint >> uint3(16, 8, 0)) & 255) / 255;
    if (source.flags & 32) return tint * (r2 < source.radius * source.radius ? source.intensity : 0);
    float q = saturate(r2 / (source.radius * source.radius));
    float cutoff = 1 - q * q;
    // All consumers share the same shutter time and emitter spectrum.
    float flux = source.intensity * cutoff * cutoff / (.25 + r2);
    return tint * flux;
}
#endif
#endif
