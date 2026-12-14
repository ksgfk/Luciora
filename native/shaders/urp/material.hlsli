#ifndef LUCIORA_URP_MATERIAL
#define LUCIORA_URP_MATERIAL
#include "common/per_view.hlsli"
#include "urp/water_medium.hlsli"

// TerrainMaterials stores category, oxidation, wax, animation and emission in the low 16 bits.
static const uint URP_WATER = 1, URP_LAVA = 2, URP_IRON = 3, URP_GOLD = 4, URP_COPPER = 5;
static const uint URP_GEM = 6, URP_ORE = 7, URP_POLISHED = 8, URP_GLAZE = 9, URP_ICE = 10;
static const uint URP_AMETHYST = 11, URP_GLASS = 12, URP_GEL = 13, URP_CLOTH = 14, URP_WOOD = 15;
static const uint URP_NETHERITE = 21, URP_REDSTONE = 22;
static const uint URP_HONEY = 23, URP_FIREFLY = 24, URP_LICHEN = 25, URP_WIRE = 26;
static const uint URP_LEAF = 16, URP_HERB = 17, URP_SCULK = 18, URP_HEART = 19, URP_OBSIDIAN = 20;

bool urpFoliage(uint k) {
    return k == URP_LEAF || k == URP_HERB || k == URP_FIREFLY || k == URP_LICHEN;
}

float3 urpFaceNormal(uint attributes) {
    return float3(int3(attributes.xxx << uint3(24, 16, 8)) >> 24) / 127;
}

bool urpSlab(uint k) {
    return k == URP_GEL || k == URP_HONEY || k == URP_GLASS || k == URP_ICE;
}

// In a closed gel model the nested cube represents the same volume.
// A single inset shell still has two interfaces and a shorter optical path.
bool urpInterior(uint material) {
    uint kind = material & 255;
    return (kind == URP_GEL || kind == URP_HONEY) && (material & 256);
}

float urpShellWidth(uint material) {
    uint kind = material & 255;
    uint width = (material >> 18) & 15;
    return (kind == URP_GEL || kind == URP_HONEY) && width ? width / 16.0 : 1;
}

struct UrpBoundary {
    float3 through;
    float3 reflection;
    float eta;
    float distance;
    float opacity;
};

// Incoherent transport through a dielectric slab. Each additional round trip
// contributes the same fraction of the previous path in each colour channel.
// The return through the back face is attenuated twice before reaching the eye.
float3 urpSlabTransmission(float2 f, float3 survival) {
    float3 turn = f.x * f.y * survival * survival;
    return (1 - f.x) * (1 - f.y) * survival / max(1e-7, 1 - turn);
}

// The volume palette stores the same two-bit family on the first shape box.
float urpSlabEta(uint family) {
    return 1 / (family == 1 ? 1.31 : family == 2 ? 1.38 : family == 3 ? 1.49 : 1.52);
}

float3 urpSlabExtinction(uint material, float4 texel) {
    uint k = material & 255;
    float3 chroma = saturate(texel.rgb / max(.01, max(texel.r, max(texel.g, texel.b))));
    float3 pigment = -log(max(.015, chroma));
    if (k == URP_HONEY) return float3(.27, .87, 2.32) + pigment * .28;
    if (k == URP_GEL) return float3(.98, .19, .85) + pigment * .35;
    if (k == URP_ICE) return float3(.36, .16, .063) + pigment * texel.a * .5;
    // Average dyed and unpigmented glass by coverage before converting
    // to optical depth. Tinted glass absorbs even in its brightest band.
    float3 mixture = lerp(1, max(.015, chroma), sqrt(texel.a));
    return .19 * texel.a - log(mixture) + ((material & 512) ? 1.8 : 0);
}

// The parallel exit interface restores the incident direction. Factor the achromatic,
// undisplaced throughput out of all three OIT phases so it is composited only once.
UrpBoundary urpBoundary(uint material, float4 texel, float cosine) {
    uint k = material & 255;
    UrpBoundary boundary;
    boundary.eta = urpSlabEta(k == URP_ICE ? 1 : k == URP_GEL ? 2 : k == URP_HONEY ? 3 : 0);
    float slab = urpShellWidth(material);
    if (k == URP_GLASS && (material & 256)) slab = .125;
    if (k == URP_HONEY && slab == 1) slab = .875;
    float sin2 = saturate(1 - cosine * cosine);
    float inside = sqrt(1 - boundary.eta * boundary.eta * sin2);
    boundary.distance = slab / inside;
    float f = urpDielectric(cosine, boundary.eta);
    float3 survival = exp(-boundary.distance * urpSlabExtinction(material, texel));
    boundary.through = urpSlabTransmission(f.xx, survival);
    boundary.reflection = f * (1 + survival * boundary.through);
    float displacement = sqrt(sin2) * boundary.distance * (inside - cosine * boundary.eta);
    float common = min(boundary.through.r, min(boundary.through.g, boundary.through.b));
    boundary.opacity = 1 - common * (1 - smoothstep(0, .18, displacement));
    return boundary;
}

// A traced path already contains the receiver. Only the unbent mode leaves
// straight-through throughput to the compositor. All OIT phases must agree.
float urpWaterCoverage(float alpha, float cosine) {
    if (WorldMedium == 1 || (ViewEffects & LC_WATER_REFRACTION)) return 1;
    return 1 - (1 - alpha) * (1 - urpDielectric(cosine, 1 / 1.333));
}
#endif
