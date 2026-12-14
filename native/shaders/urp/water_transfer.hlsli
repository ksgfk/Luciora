#ifndef LUCIORA_URP_WATER_TRANSFER
#define LUCIORA_URP_WATER_TRANSFER
#include "urp/world_volume.hlsli"

struct UrpWaterTransfer {
    float3 through;
    float3 response;
    float3 opticalDepth;
    float distance;
    bool exited;
};

// Layer order affects in-scattering, even though total optical depth
// is independent of the order. Compose each span from the near side.
void urpAppendWater(inout UrpWaterTransfer path, UrpWaterMedium medium, float distance) {
    float3 depth = (medium.absorption + medium.scattering) * distance;
    path.opticalDepth += depth;
    float3 t = exp(-depth);
    path.response += path.through * (1 - t) * medium.response;
    path.through *= t;
    path.distance += distance;
}

void urpAppendBiome(inout UrpWaterTransfer path, uint optics, float distance) {
    float4 water = urpDecodeWaterOptics(optics);
    urpAppendWater(path, urpWaterMedium(water.rgb, water.a), distance);
}

// The first interface is already known from rasterization. Intersect the
// bent segment with each cell's liquid, skipping air under falls and
// between pools. Consecutive intervals of one biome share an exponential.
UrpWaterTransfer urpWetSegment(float3 p, float3 ray, float distance, UrpWaterMedium exterior, bool firstPool = false) {
    UrpWaterTransfer path = (UrpWaterTransfer)0;
    path.through = 1;
    float3 start = urpGridPoint(p);
    int3 cell = int3(floor(start));
    int3 direction = int3(sign(ray));
    float3 stride = rcp(max(abs(ray), 1e-7));
    precise float3 offset = step(0, ray) - frac(start);
    float3 next = urpVoxelDistances(ray, offset * float3(direction) * stride);
    // Restrict the query to the cube available at every ring position.
    float3 limits = urpVoxelDistances(ray, (48 - sign(ray) * p) * stride);
    float end = min(distance, min(limits.x, min(limits.y, limits.z)));
    float entry = 0;
    float span = 0;
    uint optics = 0;
    [loop]
    for (uint i = 0; i < 3 * 96; ++i) {
        if (any(uint3(cell) >= 112) || entry >= end) break;
        float exit = min(end, min(next.x, min(next.y, next.z)));
        uint base = urpWaterSlot(uint3(cell));
        if (exit > entry) {
            float top = 0;
            if (base) top = urpLiquidTop(uint3(cell), base);
            float lengthWet = top > 0 ? exit - entry : 0;
            bool air = top == 0;
            // A full cell has no internal interface. Never compare a
            // rounded path-length ratio with 1 to decide connectivity.
            if (top > 0 && top < 1) {
                precise float head = float(cell.y - int(floor(start.y))) + (top - frac(start.y));
                if (ray.y > 1e-7) {
                    float surface = head * stride.y;
                    lengthWet = max(0, min(exit, surface) - entry);
                    air = surface <= exit;
                } else if (ray.y < -1e-7) {
                    float surface = -head * stride.y;
                    if (firstPool && surface > entry) break;
                    lengthWet = max(0, exit - max(entry, surface));
                } else if (head <= 0) {
                    air = true;
                    lengthWet = 0;
                }
            }
            if (lengthWet > 0) {
                uint value = urpWaterOpticsWord(uint3(cell), base);
                if (value != optics && span > 0) {
                    urpAppendBiome(path, optics, span);
                    span = 0;
                }
                span += lengthWet;
                optics = value;
            }
            if (firstPool && air) break;
        }
        if (exit >= end) {
            entry = end;
            break;
        }
        int3 crossed = int3(step(next, exit));
        next += stride * float3(crossed);
        cell += direction * crossed;
        entry = exit;
    }
    if (span > 0) urpAppendBiome(path, optics, span);
    path.exited = entry < end;
    if (distance > end && !path.exited) urpAppendWater(path, exterior, distance - end);
    return path;
}

float3 urpTransmittedWater(float3 p, float3 receiver, UrpWaterMedium water,
                           float distance, float3 behind, float3 irradiance) {
    float3 extent = abs(p);
    float weight = 1 - smoothstep(40, 48, max(extent.x, max(extent.y, extent.z)));
    [branch]
    if (weight > 0 && distance > 0 && (ViewEffects & LC_WATER_COLUMNS)) {
        UrpWaterTransfer path = urpWetSegment(p, normalize(receiver - p), distance, water);
        float3 local = path.through * behind + path.response * irradiance;
        if (weight == 1) return local;
        return lerp(urpWaterPath(water, distance, behind, irradiance), local, weight);
    }
    return urpWaterPath(water, distance, behind, irradiance);
}
#endif
