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

[[nodiscard]] constexpr bool ValidTitanLayerSize(const luciora_terrain_layer_desc& layer) noexcept {
    if (layer.face_count == 0u || layer.face_count > kTitanMaxFacesPerLayer || (layer.byte_size % 16u) != 0u) {
        return false;
    }
    uint64_t clusters = 0u;
    for (uint32_t b = 0u; b < LUCIORA_BUCKET_COUNT; ++b) {
        const uint32_t q = layer.buckets[b].quad_count;
        if (q) clusters += (uint64_t(q) + kTitanClusterSize - 1u) / kTitanClusterSize;
    }
    if (clusters == 0u) return false;
    const uint64_t fixedBytes = uint64_t(layer.face_count) * (kTitanHotQuadBytes + kTitanColdQuadBytes) +
                                clusters * kTitanClusterEntryBytes;
    if (layer.byte_size <= fixedBytes) return false;
    const uint64_t dictBytes = layer.byte_size - fixedBytes;
    if ((dictBytes % kTitanDictQuadBytes) != 0u) return false;
    const uint64_t dictCount = dictBytes / kTitanDictQuadBytes;
    return dictCount > 0u && dictCount <= layer.face_count;
}

[[nodiscard]] constexpr bool ValidTerrainLayerDesc(const luciora_terrain_layer_desc& layer) noexcept {
    constexpr uint64_t kMaxU32 = 0xFFFFFFFFull;
    const uint64_t faces = layer.face_count;
    const uint64_t indices = layer.index_count;
    if (layer.struct_size != sizeof(layer) || !layer.heap_resource_id || layer.layer >= LUCIORA_LAYER_COUNT ||
        !faces || faces > kMaxU32 / 6u || indices != faces * 6u || layer.reserved || (layer.byte_offset % 16u) != 0u) {
        return false;
    }
    const uint64_t faceTexel = layer.byte_offset / 16u;
    if (faceTexel > kMaxU32 || layer.face_texel_offset != faceTexel) {
        return false;
    }
    const uint64_t headers = faces * kVanillaRawHeaderBytes;
    bool layoutOk = false;
    switch (layer.format) {
        case LUCIORA_TERRAIN_VANILLA_PACKED: {
            const uint64_t bakedTexel = (layer.byte_offset + headers) / 16u;
            layoutOk = layer.byte_size > headers && ((layer.byte_size - headers) % kVanillaRawBakedQuadBytes) == 0u &&
                       ((layer.byte_size - headers) / kVanillaRawBakedQuadBytes) <= faces &&
                       bakedTexel <= kMaxU32 && layer.baked_texel_offset == bakedTexel;
            break;
        }
        case LUCIORA_TERRAIN_VANILLA_SLIM:
            layoutOk = layer.byte_size == faces * kVanillaSlimQuadBytes && layer.baked_texel_offset == 0u;
            break;
        case LUCIORA_TERRAIN_TITAN_CLUSTER_SOA: {
            const uint64_t dictBytes = faces * (kTitanHotQuadBytes + kTitanColdQuadBytes);
            const uint64_t bakedTexel = (layer.byte_offset + dictBytes) / 16u;
            layoutOk = bakedTexel <= kMaxU32 && layer.baked_texel_offset == bakedTexel && ValidTitanLayerSize(layer);
            break;
        }
        default:
            return false;
    }
    if (!layoutOk) return false;

    const bool translucent = layer.layer == LUCIORA_TRANSLUCENT;
    const bool hasIndex = layer.index_resource_id || layer.index_byte_offset || layer.index_byte_size;
    if (hasIndex) {
        if (!translucent || !layer.index_resource_id ||
            (layer.index_byte_size != indices * 2u && layer.index_byte_size != indices * 4u)) {
            return false;
        }
        const uint64_t stride = layer.index_byte_size / indices;
        if ((layer.index_byte_offset % stride) != 0u || (layer.index_byte_offset / stride) > kMaxU32) {
            return false;
        }
    } else if (translucent) {
        return false;
    }

    uint64_t cursor = 0u;
    for (uint32_t i = 0u; i < LUCIORA_BUCKET_COUNT; ++i) {
        const auto& range = layer.buckets[i];
        if (range.start_quad != cursor || range.quad_count > faces - cursor ||
            (translucent && i != 6u && range.quad_count != 0u)) {
            return false;
        }
        cursor += range.quad_count;
    }
    return cursor == faces;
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
