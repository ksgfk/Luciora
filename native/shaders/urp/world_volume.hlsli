#ifndef LUCIORA_URP_WORLD_VOLUME
#define LUCIORA_URP_WORLD_VOLUME
#include "common/per_view.hlsli"
#include <core/color.hlsli>
#include "urp/material.hlsli"

VK_BINDING(17, 0) StructuredBuffer<uint> UrpWorldVolume : register(t17, space0);

// Camera-relative to voxel coordinates within lc_world_volume, including at
// negative section boundaries and without converting a global position to float.
float3 urpGridPoint(float3 p) {
    return p + CameraFraction + float3(CameraBlock & 15) + 48;
}

uint urpSection(uint3 section) {
    return section.x + 7 * (section.z + 7 * section.y);
}

uint urpBrick(uint3 section) {
    return urpSection(section) * 192;
}

struct UrpWaterColumn {
    float depth;
    float3 tint;
    float turbidity;
};

// lc_world_volume is followed by a dense array of lc_water_section records.
// Each record stores 256 vertical columns and the optics of the 4 m biome cells.
static const uint URP_RETURN_TABLE = 343 * 192 + 8 * 25 + 344;
static const uint URP_WATER_TABLE = URP_RETURN_TABLE + 3;
static const uint URP_WATER_SECTIONS = URP_WATER_TABLE + 344;

uint urpWaterSlot(uint3 cell) {
    uint index = UrpWorldVolume[URP_WATER_TABLE + urpSection(cell >> 4)];
    return index ? URP_WATER_SECTIONS + (index - 1) * 644 : 0;
}

uint urpWaterStripe(uint3 cell, uint base) {
    uint3 local = cell & 15;
    uint stripe = 2 * (local.x + local.z * 16) + (local.y >> 3);
    return UrpWorldVolume[base + stripe] >> ((cell.y & 7) * 4);
}

uint urpWaterOpticsWord(uint3 cell, uint base) {
    uint3 local = (cell & 15) >> 2;
    uint tile = local.x + 4 * local.z + 16 * local.y;
    uint value = UrpWorldVolume[base + 512 + tile];
    uint mode = (UrpWorldVolume[base + 640 + local.y] >> (2 * (tile & 15))) & 3;
    [branch]
    if (mode == 0) return value;
    uint3 block = cell & 3;
    uint i = block.x + 4 * block.z + 16 * block.y;
    if (mode == 3) return UrpWorldVolume[value + i];
    uint bit = i * mode;
    uint codes = UrpWorldVolume[value + 2 * mode + (bit >> 5)];
    return UrpWorldVolume[value + ((codes >> (bit & 31)) & (2 * mode - 1))];
}

float4 urpDecodeWaterOptics(uint optics) {
    return float4((optics >> uint4(16, 8, 0, 24)) & 255) / 255;
}

float4 urpWaterOptics(uint3 cell, uint base) {
    return urpDecodeWaterOptics(urpWaterOpticsWord(cell, base));
}

UrpWaterColumn urpColumnAt(float3 p) {
    UrpWaterColumn column = (UrpWaterColumn)0;
    float3 q = urpGridPoint(p);
    uint3 cell = uint3(int3(floor(q)));
    [branch]
    if (!(ViewEffects & LC_WATER_COLUMNS) || any(cell >= 112)) return column;
    uint base = urpWaterSlot(cell);
    [branch]
    if (!base) return column;
    uint bits = urpWaterStripe(cell, base);
    if (!(bits & 15)) return column;
    float4 optics = urpWaterOptics(cell, base);
    column.tint = optics.rgb;
    column.turbidity = optics.a;
    // Skip up to eight occupied cells at a time. Only the top cell's
    // exposed height matters. An intervening dry nibble ends the column.
    [loop]
    while (bits & 15) {
        uint pairs = bits | (bits >> 1);
        uint dry = ~(pairs | (pairs >> 2)) & 0x11111111u;
        uint count = dry ? uint(firstbitlow(dry)) >> 2 : 8;
        uint amount = (bits >> (4 * (count - 1))) & 15;
        cell.y += count;
        column.depth = max(0, float(cell.y - 1) + amount / 9.0 - q.y);
        if ((cell.y & 7) || cell.y >= 112) break;
        if (!(cell.y & 15)) {
            base = urpWaterSlot(cell);
            if (!base) break;
        }
        bits = urpWaterStripe(cell, base);
    }
    return column;
}

bool urpSolid(int3 cell) {
    if (any(uint3(cell) >= 112)) return false;
    uint3 local = uint3(cell) & 15;
    uint index = local.x + (local.z << 4) + (local.y << 8);
    uint word = UrpWorldVolume[urpBrick(uint3(cell) >> 4) + (index >> 5)];
    return (word & (1u << (index & 31))) != 0;
}

// Only an exposed top cell has fractional height. The other cells are full.
float urpLiquidTop(uint3 cell, uint base) {
    uint stripe = urpWaterStripe(cell, base);
    uint level = stripe & 15;
    if (!level) return 0;
    bool above = (stripe & 0xf0) != 0;
    if ((cell.y & 7) == 7 && cell.y < 111) {
        uint3 next = cell + uint3(0, 1, 0);
        uint nextBase = (next.y & 15) ? base : urpWaterSlot(next);
        if (nextBase) above = (urpWaterStripe(next, nextBase) & 15) != 0;
    }
    return above ? 1 : level / 9.0;
}

float3 urpExtinction(uint word) {
    float4 optics = urpDecodeWaterOptics(word);
    UrpWaterMedium medium = urpWaterMedium(optics.rgb, optics.a);
    return medium.absorption + medium.scattering;
}

float3 urpLiquidExtinction(uint3 cell, uint base) {
    return urpExtinction(urpWaterOpticsWord(cell, base));
}

// Intersect just this DDA interval with the liquid below the local surface.
float urpLiquidFraction(uint3 cell, uint base, float y0, float y1) {
    float top = urpLiquidTop(cell, base);
    if (!top) return 0;
    return saturate((top - min(y0, y1)) / max(1e-6, abs(y1 - y0)));
}

float3 urpLiquidInterval(uint3 cell, uint base, float y0, float y1) {
    float fraction = urpLiquidFraction(cell, base, y0, y1);
    return fraction > 0 ? fraction * urpLiquidExtinction(cell, base) : 0;
}

// Select parallel axes explicitly. A lerp from a distant sentinel can
// subtract that sentinel and add it back, rounding away the low bits.
float3 urpVoxelDistances(float3 ray, float3 t) {
    return float3(abs(ray.x) < 1e-7 ? 512 : t.x,
                  abs(ray.y) < 1e-7 ? 512 : t.y,
                  abs(ray.z) < 1e-7 ? 512 : t.z);
}

// The sparse directory uses one row per (Y,Z), followed by profile offsets.
// A cell without geometry costs one mask test inside a detailed section.
uint urpDetailSlot(int3 cell) {
    return UrpWorldVolume[343 * 192 + 8 * 25 + urpSection(uint3(cell) >> 4)];
}

// Preserve which two planes the segment meets. At a tie choose the
// more nearly perpendicular face, independent of the ray direction.
float4 urpBoxInterval(uint packed, float3 origin, float3 ray, float3 stride) {
    float3 lo = float3((packed.xxx >> uint3(0, 5, 10)) & 31) / 32;
    float3 hi = (float3((packed.xxx >> uint3(15, 20, 25)) & 31) + 1) / 32;
    // Parallel rays belong to exactly one of two adjacent, half-open boxes.
    float3 outside = max(step(hi, origin), 1 - step(lo, origin));
    if (any(outside * (1 - step(1e-7, abs(ray))))) return 0;
    float3 inverse = sign(ray) * stride;
    float3 a = (lo - origin) * inverse;
    float3 b = (hi - origin) * inverse;
    float3 begin = -urpVoxelDistances(ray, -min(a, b));
    float3 end = urpVoxelDistances(ray, max(a, b));
    float first = max(begin.x, max(begin.y, begin.z));
    float last = min(end.x, min(end.y, end.z));
    float3 front = abs(ray) * step(first, begin);
    float3 back = abs(ray) * step(end, last);
    return float4(first, last, max(front.x, max(front.y, front.z)), max(back.x, max(back.y, back.z)));
}

// The caller supplies the same parameterization as its water interval.
// A raster shadow already accounts for opaque geometry in its own atlas.
bool urpDetailBlocked(uint section, int3 cell, float3 start, float3 ray, float3 stride, float entry, float exit,
                      bool checkSolids, inout float3 opticalDepth) {
    uint3 local = uint3(cell) & 15;
    uint row = UrpWorldVolume[section + local.z + (local.y << 4)];
    uint bit = 1u << local.x;
    if (!(row & bit)) return false;
    uint rank = countbits(row & (bit - 1));
    uint profile = section + UrpWorldVolume[section + (row >> 16) + rank];
    uint material = UrpWorldVolume[profile];
    bool opaque = (material & 0xffffffu) == 0;
    if (opaque && !checkSolids) return false;
    float through = 0;
    float2 front = float2(512, 0), back = float2(-512, 0);
    [loop]
    for (uint i = 0; i < (material >> 24); ++i) {
        uint bounds = UrpWorldVolume[profile + 1 + i];
        float4 box = urpBoxInterval(bounds, start - cell, ray, stride);
        float distance = min(exit, box.y) - max(entry, box.x);
        if (distance <= 0) continue;
        if (opaque) return true;
        through += distance;
        if (box.x < front.x) front = box.xz;
        if (box.y > back.x) back = box.yw;
    }
    if (through <= 0 || dot(ray, ray) <= 1e-14) return false;
    // One interface pair for the entire shape, even when adjacent
    // boxes split a flat pane. Do not invent an interface at an endpoint
    // in the interior. The DDA parameter may be metres or a fraction.
    float inverseLength = rsqrt(dot(ray, ray));
    float2 cosine = saturate(float2(front.y, back.y) * inverseLength);
    float eta = urpSlabEta(UrpWorldVolume[profile + 1] >> 30);
    float2 f = float2(front.x >= entry - 1e-6 ? urpDielectric(cosine.x, eta) : 0,
                      back.x <= exit + 1e-6 ? urpDielectric(cosine.y, eta) : 0);
    float distance = through / inverseLength;
    // A parallel exit restores the light direction. At corners retain
    // the straight chord and the two different interface losses.
    if (front.y == back.y && all(f > 0))
        distance *= cosine.x * rsqrt(1 - eta * eta * (1 - cosine.x * cosine.x));
    float3 bulk = float3((material.xxx >> uint3(16, 8, 0)) & 255) / 255;
    float3 survival = pow(max(1.0 / 255.0, bulk), distance);
    float3 transmission = urpSlabTransmission(f, survival);
    opticalDepth -= inverseLength * log(max(1e-7, transmission));
    return false;
}

struct UrpSubmergedRay {
    float distance;
    float3 opticalDepth;
    bool blocked;
};

// Trace a unit upward refracted ray to its FIRST exit. A bridge above
// this interface belongs to the air-side shadow map. A submerged wall
// belongs to this segment, even when it ends below the vertical column.
UrpSubmergedRay urpWaterExit(float3 p, float3 ray, float extent) {
    UrpSubmergedRay path = (UrpSubmergedRay)0;
    float3 origin = urpGridPoint(p);
    int3 initial = int3(floor(origin));
    int3 cell = initial;
    // Subtract inside the unit cell before multiplication. Reassociating
    // plane * stride - origin * stride loses precision near a grid edge.
    precise float3 fraction = frac(origin);
    float3 stride = rcp(max(abs(ray), 1e-7));
    int3 signRay = int3(sign(ray));
    precise float3 boundaryOffset = step(0, ray) - fraction;
    float3 next = boundaryOffset * float3(signRay) * stride;
    next = urpVoxelDistances(ray, next);
    float3 extinction = 0;
    uint previous = ~0u;
    [loop]
    for (uint i = 0; i < 3 * 112; ++i) {
        if (any(uint3(cell) >= 112)) {
            float lengthLeft = max(0, extent - path.distance);
            path.opticalDepth += extinction * lengthLeft;
            path.distance += lengthLeft;
            break;
        }
        if (i && urpSolid(cell)) {
            path.blocked = true;
            break;
        }
        uint base = urpWaterSlot(uint3(cell));
        if (!base) break;
        float fill = urpLiquidTop(uint3(cell), base);
        if (!fill) break;
        precise float height = float(cell.y - initial.y) + (fill - fraction.y);
        float surface = height * stride.y;
        if (surface <= path.distance) break;
        // A palette can change medium inside one 4^3 tile. Compare the
        // resolved word, including the valid all-ones colour on entry.
        uint optics = urpWaterOpticsWord(uint3(cell), base);
        if (!i || optics != previous) {
            extinction = urpExtinction(optics);
            previous = optics;
        }
        float boundary = min(next.x, min(next.y, next.z));
        float end = fill < 1 ? min(boundary, surface) : boundary;
        if (ViewEffects & LC_LIGHT_GEOMETRY) {
            uint detail = urpDetailSlot(cell);
            if (detail) {
                if (urpDetailBlocked(detail, cell, origin, ray, stride, path.distance, end, true, path.opticalDepth)) {
                    path.blocked = true;
                    break;
                }
            }
        }
        path.opticalDepth += extinction * max(0, end - path.distance);
        path.distance = end;
        if (fill < 1 && end >= surface) break;
        int3 advance = int3(step(next, boundary));
        next += stride * float3(advance);
        cell += signRay * advance;
    }
    return path;
}

// Active interval on the ray in its original [0, 1] parameterization.
// Orient all three axes forward to avoid multiplying infinity by zero
// for a parallel ray on the grid boundary.
float2 urpGridRange(float3 origin, float3 ray, float3 stride) {
    float3 target = origin + ray;
    if (any(max(origin, target) < 0) || any(min(origin, target) >= 112)) return 0;
    float3 start = float3(ray.x < 0 ? 112 - origin.x : origin.x,
                          ray.y < 0 ? 112 - origin.y : origin.y,
                          ray.z < 0 ? 112 - origin.z : origin.z);
    float3 nearPlane = -start * stride;
    float3 farPlane = (112 - start) * stride;
    float first = max(0, max(nearPlane.x, max(nearPlane.y, nearPlane.z)));
    float last = min(1, min(farPlane.x, min(farPlane.y, farPlane.z)));
    return float2(first, last);
}

// Full cubes block only the open segment. Liquid in either endpoint also
// attenuates the ray. Advancing tied axes together skips edge-only contacts.
float3 urpLightPath(float3 receiver, float3 source, bool checkSolids, float3 exterior = 0) {
    float3 ray = source - receiver;
    if (!(ViewEffects & LC_WORLD_VOLUME)) return exp(-exterior * length(ray));
    float3 start = urpGridPoint(receiver);
    int3 cell = int3(floor(start)), end = int3(floor(urpGridPoint(source)));
    float3 stride = rcp(max(abs(ray), 1e-7));
    float entry = 0, exit = 1;
    float3 opticalDepth = 0;
    [branch]
    if (any(uint3(cell) >= 112) || any(uint3(end) >= 112)) {
        float2 interval = urpGridRange(start, ray, stride);
        if (interval.y <= interval.x) return exp(-exterior * length(ray));
        entry = interval.x;
        exit = interval.y;
        opticalDepth = exterior * (entry + 1 - exit);
        if (any(uint3(cell) >= 112)) {
            cell = clamp(int3(floor(start + ray * entry)), 0, 111);
            if (checkSolids && any(cell != end) && urpSolid(cell)) return 0;
        }
    }
    bool wet = (ViewEffects & LC_WATER_COLUMNS) != 0;
    uint base = wet ? urpWaterSlot(uint3(cell)) : 0;
    bool detailed = (ViewEffects & LC_LIGHT_GEOMETRY) != 0;
    uint detail = detailed ? urpDetailSlot(cell) : 0;
    if (!detail && !base && ((!checkSolids && all((cell >> 4) == (end >> 4))) || all(cell == end)))
        return exp(-opticalDepth * length(ray));
    int3 direction = int3(sign(ray));
    precise float3 offset = (float3(cell) - start) + step(0, ray);
    float3 next = offset * float3(direction) * stride;
    next = urpVoxelDistances(ray, next);
    // The segment crosses at most the sum of the grid's three dimensions.
    [loop]
    for (uint i = 0; i < 3 * 112; i++) {
        float t = min(exit, min(next.x, min(next.y, next.z)));
        if (detail && t > entry) {
            if (urpDetailBlocked(detail, cell, start, ray, stride, entry, t, checkSolids && any(cell != end), opticalDepth)) return 0;
        }
        if (base && t > entry) {
            float y = start.y - cell.y;
            opticalDepth += (t - entry) * urpLiquidInterval(uint3(cell), base, y + ray.y * entry, y + ray.y * t);
        }
        if (t >= exit || all(cell == end)) break;
        int3 advance = int3(step(next, t));
        int3 previous = cell;
        cell += advance * direction;
        if (any(uint3(cell) >= 112)) break;
        if (checkSolids && any(cell != end) && urpSolid(cell)) return 0;
        if (any((cell >> 4) != (previous >> 4))) {
            if (wet) base = urpWaterSlot(uint3(cell));
            if (detailed) detail = urpDetailSlot(cell);
        }
        next += stride * float3(advance);
        entry = t;
    }
    return exp(-opticalDepth * length(ray));
}

struct UrpAirSample {
    float sky, block, water;
    float3 tint;
    float density;
    // Swamp, pale garden, lush caves, deep dark in the Overworld.
    // Basalt, soul sand, crimson and warped forest in the Nether.
    float4 habitat;
};

// Relative scattering colour and extinction for the local biome. Regional
// samples blend across boundaries even if the viewer stays in a different biome.
float4 urpAerosol(uint region) {
    if (region == 1) return float4(.77, .92, .68, 2.3);
    if (region == 2) return float4(.84, .95, 1, 3.1);
    if (region == 3) return float4(.52, 1, .78, 1.6);
    if (region == 4) return float4(.12, .32, .42, 2.6);
    if (region == 5) return float4(1, .76, .48, .58);
    if (region == 6) return float4(.80, .74, .82, 1.65);
    if (region == 7) return float4(.29, .88, 1, 1.1);
    if (region == 8) return float4(1, .26, .32, 1.25);
    if (region == 9) return float4(.23, .95, .85, 1.25);
    return 1;
}

UrpAirSample urpAirAt(float3 p) {
    UrpAirSample result;
    result.sky = EyeSky;
    result.block = EyeBlock;
    result.water = WorldMedium == 1 ? 1 : 0;
    result.tint = 1;
    result.density = 1;
    result.habitat = 0;
    float3 q = (urpGridPoint(p) - 2.5) / 4;
    if (!(ViewEffects & LC_WORLD_VOLUME) || any(q < -1) || any(q >= 28)) return result;
    int3 base = int3(floor(q));
    float3 fractions = frac(q);
    float4 air = 0;
    float4 aerosol = 0;
    [unroll]
    for (uint i = 0; i < 8; ++i) {
        uint3 offset = (i >> uint3(0, 1, 2)) & 1;
        uint3 cell = uint3(base + int3(offset));
        if (any(cell >= 28)) continue;
        uint3 local = cell & 3;
        uint word = UrpWorldVolume[urpBrick(cell >> 2) + 128 + local.x + 4 * local.z + 16 * local.y];
        if (!(word >> 31)) continue;
        float3 w = lerp(1 - fractions, fractions, float3(offset));
        float weight = w.x * w.y * w.z;
        air += weight * float4(float3((word >> uint3(0, 8, 16)) & 255) / float3(120, 120, 8), 1);
        uint region = (word >> 24) & 127;
        aerosol += weight * urpAerosol(region);
        uint first = WorldEnvironment == LC_NETHER ? 6 : 1;
        result.habitat += weight * float4(region == first + uint4(0, 1, 2, 3));
    }
    float missing = saturate(1 - air.w);
    result.sky = air.x + result.sky * missing;
    result.block = air.y + result.block * missing;
    result.water = air.z + result.water * missing;
    result.tint = aerosol.rgb + missing;
    result.density = aerosol.w + missing;
    return result;
}


// Three camera-centred sections in each dimension contain submerged
// return samples. A zero bit omits a whole section without padding.
uint urpReturnSample(uint3 cell, uint mask, uint base) {
    uint3 brick = cell >> 4;
    uint bit = 1u << (brick.x + 3 * (brick.z + 3 * brick.y));
    if (!(mask & bit)) return 0;
    uint3 local = cell & 15;
    uint offset = countbits(mask & (bit - 1)) * 4096;
    return UrpWorldVolume[base + offset + local.x + 16 * (local.z + 16 * local.y)];
}

struct UrpBedHit {
    float3 p;
    float3 normal;
    uint material;
    float3 transmission;
    float2 light;
    float emission;
};

// The material tail follows every resident 16^3 section. Bounds are
// checked against the buffer slice, also for a malformed material index.
float3 urpBedAlbedo(Texture2D<float4> atlas, UrpBedHit hit, float footprint) {
    uint code = hit.material;
    if (code & 0x40000000u) {
        uint start = UrpWorldVolume[URP_RETURN_TABLE + 1] + 4096 * countbits(UrpWorldVolume[URP_RETURN_TABLE]);
        uint material = start + 18 * (code & 16383);
        uint count, stride;
        UrpWorldVolume.GetDimensions(count, stride);
        if (material + 18 > count) return 0;
        float3 axis = abs(hit.normal);
        float3 pos = frac(hit.p + CameraFraction);
        float2 uv;
        uint side;
        if (axis.y >= max(axis.x, axis.z)) {
            side = hit.normal.y > 0 ? 1 : 0;
            uv = pos.xz;
        } else if (axis.z >= axis.x) {
            side = hit.normal.z > 0 ? 3 : 2;
            uv = pos.xy;
        } else {
            side = hit.normal.x > 0 ? 5 : 4;
            uv = pos.zy;
        }
        uint face = material + 3 * side;
        uint origin = UrpWorldVolume[face];
        uint extent = UrpWorldVolume[face + 1];
        uint mapping = UrpWorldVolume[face + 2];
        if (extent) {
            uint w, h, levels;
            atlas.GetDimensions(0, w, h, levels);
            float2 base = uint2(origin & 65535, origin >> 16);
            float2 size = uint2(extent & 65535, extent >> 16);
            if (any(size < 1) || any(base + size > float2(w, h))) return 0;
            if (mapping & 1) uv = uv.yx;
            if (mapping & 2) uv.x = 1 - uv.x;
            if (mapping & 4) uv.y = 1 - uv.y;
            // Keep magnified texels discrete, filter the projected cone at
            // minification, and keep both trilinear taps inside the sprite.
            float2 texel = uv * size;
            float2 edge = round(texel);
            float2 width = clamp(size * footprint, .0001, 1);
            texel = edge - .5 + saturate((texel - edge) / width + .5);
            float maxLevel = min(float(levels - 1), floor(log2(min(size.x, size.y))));
            float lod = min(maxLevel, log2(max(1, footprint * max(size.x, size.y))));
            float guard = .5 * exp2(ceil(lod));
            float2 coord = (base + clamp(texel, guard, size - guard)) / float2(w, h);
            float3 value = atlas.SampleLevel(LinearClampSampler, coord, lod).rgb;
            if (mapping & 8) {
                float3 tint = float3((code.xxx >> uint3(22, 18, 14)) & 15) / 15;
                value *= srgb_to_linear(tint);
            }
            return value;
        }
        code = mapping;
    }
    float3 pigment = float3((code.xxx >> uint3(16, 8, 0)) & 255) / 255;
    return pigment * pigment;
}

// A miss must stay a miss across section boundaries, dry gaps and the
// edge of the resident ring. The 16 m sphere fits at any camera fraction.
bool urpFindBed(float3 p, float3 ray, out UrpBedHit hit) {
    hit = (UrpBedHit)0;
    if (!(ViewEffects & LC_WATER_COLUMNS) || ray.y >= 0 || dot(p, p) >= 256) return false;
    uint mask = UrpWorldVolume[URP_RETURN_TABLE];
    if (!mask) return false;
    uint base = UrpWorldVolume[URP_RETURN_TABLE + 1];
    float3 start = urpGridPoint(p) - 32;
    int3 cell = int3(floor(start));
    int3 advance = int3(sign(ray));
    float3 stride = rcp(max(abs(ray), 1e-7));
    float3 next = urpVoxelDistances(ray, abs(step(0, ray) - frac(start)) * stride);
    float entry = 0;
    float3 normal = 0;
    float3 opticalDepth = 0;
    uint liquid = 0;
    // A line in the sphere crosses at most ceil(32 * sqrt(3)) + 3 faces.
    [loop]
    for (uint i = 0; i < 60; ++i) {
        if (any(uint3(cell) >= 48)) break;
        uint sampleData = urpReturnSample(cell, mask, base);
        if (sampleData & 0x80000000u) {
            if (!liquid) return false;
            hit.p = p + entry * ray;
            hit.normal = normal;
            hit.material = sampleData;
            hit.light = float2((liquid.xx >> uint2(4, 0)) & 15) / 15;
            hit.emission = ((sampleData >> (sampleData & 0x40000000u ? 26 : 24)) & 15) / 15.0;
            hit.transmission = exp(-opticalDepth);
            return true;
        }
        float end = min(next.x, min(next.y, next.z));
        if (sampleData & 256) {
            liquid = sampleData;
            uint3 voxel = uint3(cell + 32);
            uint water = urpWaterSlot(voxel);
            if (!water) break;
            opticalDepth += urpLiquidExtinction(voxel, water) * max(0, end - entry);
        } else if (liquid || end > .5) {
            break;
        }
        float3 q = p + end * ray;
        if (dot(q, q) >= 256) break;
        int3 crossed = int3(next <= end);
        normal = -normalize(float3(crossed * advance));
        cell += crossed * advance;
        next += crossed * stride;
        entry = end;
    }
    return false;
}
#endif
