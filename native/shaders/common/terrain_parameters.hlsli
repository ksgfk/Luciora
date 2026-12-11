#include <core/platform.hlsli>
VK_BINDING(15, 2) cbuffer LcTerrainParams : register(b15, space2) {
    float4 AtlasSizeAndInverse;
    uint4 TerrainFade;
};
