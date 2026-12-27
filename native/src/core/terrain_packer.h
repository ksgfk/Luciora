#pragma once

#include <luciora/gpu.h>

#include <algorithm>
#include <cstdint>

namespace luciora {

inline constexpr uint32_t kVanillaRawHeaderBytes = 32u;
inline constexpr uint32_t kVanillaRawBakedQuadBytes = 128u;
inline constexpr uint32_t kVanillaSlimQuadBytes = 80u;
inline constexpr uint32_t kTitanClusterSize = 64u;
inline constexpr uint32_t kTitanHotQuadBytes = 32u;
inline constexpr uint32_t kTitanColdQuadBytes = 16u;
inline constexpr uint32_t kTitanDictQuadBytes = 48u;
inline constexpr uint32_t kTitanClusterEntryBytes = 16u;
inline constexpr uint32_t kTitanMaxFacesPerLayer = 1u << 20u;
inline constexpr float kVanillaSlimOriginBias = -8.0f;
inline constexpr float kVanillaSlimPosScale = 2048.0f;
inline constexpr float kVanillaSlimInvPosScale = 1.0f / 2048.0f;

[[nodiscard]] constexpr uint32_t TitanMinClusters(uint32_t faceCount) noexcept {
    return (faceCount + kTitanClusterSize - 1u) / kTitanClusterSize;
}

[[nodiscard]] constexpr uint32_t TitanMaxClusters(luciora_terrain_layer layer, uint32_t faceCount) noexcept {
    if (layer == LUCIORA_TRANSLUCENT) {
        return TitanMinClusters(faceCount);
    }
    const uint32_t activeBuckets = std::min(faceCount, LUCIORA_BUCKET_COUNT);
    const uint32_t upper = (faceCount + (kTitanClusterSize - 1u) * activeBuckets) / kTitanClusterSize;
    return std::min(faceCount, upper);
}

[[nodiscard]] constexpr uint64_t TitanMinLayerBytes(uint32_t faceCount) noexcept {
    return uint64_t(faceCount) * (kTitanHotQuadBytes + kTitanColdQuadBytes) +
           kTitanDictQuadBytes +
           uint64_t(TitanMinClusters(faceCount)) * kTitanClusterEntryBytes;
}

[[nodiscard]] constexpr uint64_t TitanMaxLayerBytes(luciora_terrain_layer layer, uint32_t faceCount) noexcept {
    return uint64_t(faceCount) * (kTitanHotQuadBytes + kTitanColdQuadBytes + kTitanDictQuadBytes) +
           uint64_t(TitanMaxClusters(layer, faceCount)) * kTitanClusterEntryBytes;
}

[[nodiscard]] bool MeasureTerrainLayer(
    luciora_gpu_terrain_layout layout,
    luciora_terrain_layer layer,
    uint64_t srcBytes,
    uint32_t faceCount,
    uint64_t& outPackedBytes) noexcept;

[[nodiscard]] bool PackTerrainLayer(
    luciora_gpu_terrain_layout layout,
    luciora_terrain_layer layer,
    uint32_t packFlags,
    const void* srcData,
    uint64_t srcBytes,
    uint32_t faceCount,
    void* dstData,
    uint64_t dstCapacity,
    luciora_gpu_pack_terrain_result& outResult) noexcept;

}  // namespace luciora
