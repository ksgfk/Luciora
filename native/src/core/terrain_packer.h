#pragma once

#include <luciora/gpu.h>

#include <cstdint>

namespace luciora {

inline constexpr uint32_t kVanillaRawHeaderBytes = 32u;
inline constexpr uint32_t kVanillaRawBakedQuadBytes = 128u;
inline constexpr uint32_t kVanillaSlimQuadBytes = 80u;
inline constexpr float kVanillaSlimOriginBias = -8.0f;
inline constexpr float kVanillaSlimPosScale = 2048.0f;
inline constexpr float kVanillaSlimInvPosScale = 1.0f / 2048.0f;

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
