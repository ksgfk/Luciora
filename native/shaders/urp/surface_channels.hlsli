#ifndef LUCIORA_URP_SURFACE_CHANNELS
#define LUCIORA_URP_SURFACE_CHANNELS
#include "urp/brdf.hlsli"

// The G-buffer scene is opaque. Its alpha is private until terrain
// lighting resolves it. Keep each value in the normalized, finite
// binary16 range, including a fully hidden or unlit surface.
float urpPackCoverage(float visibility, float selfShadow) {
    uint code = uint(round(255 * saturate(visibility))) | (uint(round(31 * saturate(selfShadow))) << 8);
    return f16tof32(0x0400u + code);
}

bool urpHasCoverage(float alpha) {
    return alpha >= f16tof32(0x0400u) && alpha <= f16tof32(0x23ffu);
}

float2 urpCoverage(float alpha) {
    uint code = clamp(f32tof16(alpha), 0x0400u, 0x23ffu) - 0x0400u;
    return float2((code & 255) / 255.0, (code >> 8) / 31.0);
}

// SurfaceDistance.y is an unfiltered binary16 channel. Keep every code in the
// finite, normal range [0x0400, 0x7bff] and use the sign for animated pixels.
// Block light uses half-levels to preserve every MC 0..15 light value exactly.
// The last occlusion bin partitions into eight rows of 256 words.
// Lava has neither coat nor transmission. Cloth has coat but no
// transmission. These constraints leave a frost bit on every other
// material, including translucent foliage and LabPBR surfaces.
float urpPackChannels(UrpSurface s, float block, uint material) {
    uint light = uint(round(30 * saturate(block)));
    uint coat = uint(round(7 * saturate(s.coat)));
    uint transmission = uint(round(7 * saturate(s.transmission)));
    uint ao = uint(round(6 * saturate(s.occlusion)));
    bool lava = (material & 255) == URP_LAVA;
    uint code = light | (coat << 5) | (uint(s.sheen > 0) << 8) | (transmission << 9) | (ao << 12);
    if (lava) code = 0x7000u | (ao << 5) | light;
    else if (s.sheen == URP_FIBRE_SHEEN) code = 0x7000u | ((ao + 1) << 8) | (coat << 5) | light;
    float value = f16tof32(0x0400u + code);
    return lava || (material & (1u << 11)) ? -value : value;
}

uint urpChannelsCode(float value) {
    return max(0x0400u, f32tof16(abs(value))) - 0x0400u;
}

float urpBlockSample(uint code) {
    return (code & 31) / 30.0;
}

float urpBlockLevel(uint code) {
    float level = urpBlockSample(code);
    return (code >> 8) == 0x70u ? -1 - level : level;
}

void urpSurfaceChannels(inout UrpSurface s, uint code, float frostSheen) {
    uint row = code >> 8;
    bool lava = row == 0x70u;
    bool fibre = row > 0x70u;
    uint film = (code >> 5) & 7;
    s.coat = lava ? 0 : film / 7.0;
    s.sheen = fibre ? URP_FIBRE_SHEEN : ((code & 256) ? frostSheen : 0);
    s.transmission = row >= 0x70u ? 0 : ((code >> 9) & 7) / 7.0;
    s.occlusion = (lava ? film : fibre ? row - 0x71u : code >> 12) / 6.0;
}
#endif
