#include "core/terrain_packer.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

namespace luciora {
namespace {

constexpr uint32_t kBucketOther = 6u;

uint32_t ReadU32(const uint8_t* ptr) noexcept {
    uint32_t value = 0u;
    std::memcpy(&value, ptr, sizeof(value));
    return value;
}

float ReadF32(const uint8_t* ptr) noexcept {
    float value = 0.0f;
    std::memcpy(&value, ptr, sizeof(value));
    return value;
}

void WriteU32(uint8_t* ptr, uint32_t value) noexcept {
    std::memcpy(ptr, &value, sizeof(value));
}

uint16_t QuantizePos(float coord) noexcept {
    const float scaled = (coord - kVanillaSlimOriginBias) * kVanillaSlimPosScale;
    if (!(scaled > 0.0f)) return 0u;
    if (scaled >= 65535.0f) return 65535u;
    return static_cast<uint16_t>(std::lround(scaled));
}

uint8_t QuantizeColorChannel(float value) noexcept {
    const float clamped = std::clamp(value, 0.0f, 1.0f) * 255.0f;
    return static_cast<uint8_t>(std::lround(clamped));
}

// Matches FaceBuckets.direction in Java: both triangles lie in one axial plane with consistent winding.
uint32_t ClassifyDirection(const uint8_t* quad) noexcept {
    for (uint32_t axis = 0u; axis < 3u; ++axis) {
        const uint32_t p = axis * 4u;
        const float plane = ReadF32(quad + p);
        if (plane != ReadF32(quad + p + 32u) || plane != ReadF32(quad + p + 64u) ||
            plane != ReadF32(quad + p + 96u)) {
            continue;
        }
        const uint32_t u = ((axis + 1u) % 3u) * 4u;
        const uint32_t v = ((axis + 2u) % 3u) * 4u;
        const double x = ReadF32(quad + u);
        const double y = ReadF32(quad + v);
        const double dx = ReadF32(quad + u + 64u) - x;
        const double dy = ReadF32(quad + v + 64u) - y;
        const double first = (ReadF32(quad + u + 32u) - x) * dy - (ReadF32(quad + v + 32u) - y) * dx;
        const double second = dx * (ReadF32(quad + v + 96u) - y) - dy * (ReadF32(quad + u + 96u) - x);
        if (first > 0.0 && second > 0.0) return axis * 2u;
        if (first < 0.0 && second < 0.0) return axis * 2u + 1u;
        return kBucketOther;
    }
    return kBucketOther;
}

bool ValidateSource(uint64_t srcBytes, uint32_t faceCount, uint64_t& headersBytes, uint32_t& dictCount) noexcept {
    if (faceCount == 0u || faceCount > (UINT32_MAX / 6u)) return false;
    headersBytes = uint64_t(faceCount) * kVanillaRawHeaderBytes;
    if (srcBytes <= headersBytes) return false;
    const uint64_t dictBytes = srcBytes - headersBytes;
    if ((dictBytes % kVanillaRawBakedQuadBytes) != 0u) return false;
    const uint64_t quads = dictBytes / kVanillaRawBakedQuadBytes;
    if (quads == 0u || quads > faceCount) return false;
    dictCount = static_cast<uint32_t>(quads);
    return true;
}

void EncodeVanillaSlimQuad(const uint8_t* face, const uint8_t* quad, bool extendedColor, uint8_t* dst) noexcept {
    const uint32_t ax = ReadU32(face + 0u);
    const uint32_t ay = ReadU32(face + 4u);
    const uint32_t az = ReadU32(face + 8u);
    const uint32_t aw = ReadU32(face + 12u);
    const uint32_t bx = ReadU32(face + 16u);

    const float gx = (static_cast<float>(ax & 255u) - 7.0f) / 15.0f;
    const float gy = (static_cast<float>((ax >> 8u) & 255u) - 7.0f) / 15.0f;
    const float gz = (static_cast<float>((ax >> 16u) & 255u) - 7.0f) / 15.0f;

    const float baseR = static_cast<float>((ay >> 8u) & 255u) * (1.0f / 255.0f);
    const float baseG = static_cast<float>((ay >> 16u) & 255u) * (1.0f / 255.0f);
    const float baseB = static_cast<float>((ay >> 24u) & 255u) * (1.0f / 255.0f);
    const float baseA = extendedColor ? (static_cast<float>(ay & 255u) * (1.0f / 255.0f)) : 1.0f;

    std::array<uint32_t, 4> packedColors{};
    for (uint32_t corner = 0u; corner < 4u; ++corner) {
        const uint8_t* v = quad + corner * 32u;
        const uint16_t qx = QuantizePos(gx + ReadF32(v + 0u));
        const uint16_t qy = QuantizePos(gy + ReadF32(v + 4u));
        const uint16_t qz = QuantizePos(gz + ReadF32(v + 8u));
        const uint32_t uBits = ReadU32(v + 12u);
        const uint32_t vBits = ReadU32(v + 16u);
        const uint32_t lightWord = corner < 2u ? aw : bx;
        const uint32_t light16 = (lightWord >> ((corner & 1u) * 16u)) & 0xFFFFu;

        uint8_t* outCorner = dst + corner * 16u;
        WriteU32(outCorner + 0u, static_cast<uint32_t>(qx) | (static_cast<uint32_t>(qy) << 16u));
        WriteU32(outCorner + 4u, static_cast<uint32_t>(qz) | (light16 << 16u));
        WriteU32(outCorner + 8u, uBits);
        WriteU32(outCorner + 12u, vBits);

        const float brightness = static_cast<float>((az >> (8u * corner)) & 255u) * (1.0f / 255.0f);
        float r = baseR * brightness;
        float g = baseG * brightness;
        float b = baseB * brightness;
        float a = baseA;
        if (extendedColor) {
            const uint32_t tint = ReadU32(v + 20u);
            r *= static_cast<float>(tint & 255u) * (1.0f / 255.0f);
            g *= static_cast<float>((tint >> 8u) & 255u) * (1.0f / 255.0f);
            b *= static_cast<float>((tint >> 16u) & 255u) * (1.0f / 255.0f);
            a *= static_cast<float>((tint >> 24u) & 255u) * (1.0f / 255.0f);
        }
        packedColors[corner] =
            static_cast<uint32_t>(QuantizeColorChannel(r)) |
            (static_cast<uint32_t>(QuantizeColorChannel(g)) << 8u) |
            (static_cast<uint32_t>(QuantizeColorChannel(b)) << 16u) |
            (static_cast<uint32_t>(QuantizeColorChannel(a)) << 24u);
    }
    uint8_t* colorWord = dst + 64u;
    for (uint32_t corner = 0u; corner < 4u; ++corner) {
        WriteU32(colorWord + corner * 4u, packedColors[corner]);
    }
}

}  // namespace

bool MeasureTerrainLayer(
    luciora_gpu_terrain_layout layout,
    luciora_terrain_layer layer,
    uint64_t srcBytes,
    uint32_t faceCount,
    uint64_t& outPackedBytes) noexcept {
    if (layer >= LUCIORA_LAYER_COUNT) return false;
    uint64_t headersBytes = 0u;
    uint32_t dictCount = 0u;
    if (!ValidateSource(srcBytes, faceCount, headersBytes, dictCount)) return false;
    switch (layout) {
        case LUCIORA_GPU_TERRAIN_LAYOUT_NATIVE_RAW:
            outPackedBytes = srcBytes;
            return true;
        case LUCIORA_GPU_TERRAIN_LAYOUT_VANILLA_SLIM:
            outPackedBytes = uint64_t(faceCount) * kVanillaSlimQuadBytes;
            return true;
        default:
            return false;
    }
}

bool PackTerrainLayer(
    luciora_gpu_terrain_layout layout,
    luciora_terrain_layer layer,
    uint32_t packFlags,
    const void* srcData,
    uint64_t srcBytes,
    uint32_t faceCount,
    void* dstData,
    uint64_t dstCapacity,
    luciora_gpu_pack_terrain_result& outResult) noexcept try {
    if (!srcData || !dstData || layer >= LUCIORA_LAYER_COUNT || (packFlags & ~static_cast<uint32_t>(LUCIORA_GPU_PACK_EXTENDED_COLOR)) != 0u) {
        return false;
    }
    uint64_t packedBytes = 0u;
    if (!MeasureTerrainLayer(layout, layer, srcBytes, faceCount, packedBytes) || dstCapacity < packedBytes) {
        return false;
    }
    uint64_t headersBytes = 0u;
    uint32_t dictCount = 0u;
    if (!ValidateSource(srcBytes, faceCount, headersBytes, dictCount)) return false;

    const auto* src = static_cast<const uint8_t*>(srcData);
    const uint8_t* dict = src + headersBytes;
    auto* dst = static_cast<uint8_t*>(dstData);
    const bool directional = layer != LUCIORA_TRANSLUCENT;
    const bool extendedColor = (packFlags & LUCIORA_GPU_PACK_EXTENDED_COLOR) != 0u;

    std::array<float, 6> bounds{
        std::numeric_limits<float>::infinity(),
        std::numeric_limits<float>::infinity(),
        std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity()};
    std::array<uint32_t, LUCIORA_BUCKET_COUNT> counts{};

    constexpr size_t kStackBucketCapacity = 2048u;
    std::array<uint8_t, kStackBucketCapacity> dictBucketsStack{};
    std::array<uint8_t, kStackBucketCapacity> faceBucketsStack{};
    uint8_t* dictBuckets = nullptr;
    uint8_t* faceBuckets = nullptr;
    if (directional) {
        if (dictCount <= dictBucketsStack.size()) {
            dictBuckets = dictBucketsStack.data();
        } else {
            thread_local std::vector<uint8_t> dictBucketsHeap;
            dictBucketsHeap.resize(dictCount);
            dictBuckets = dictBucketsHeap.data();
        }
        for (uint32_t q = 0u; q < dictCount; ++q) {
            const uint8_t* quad = dict + uint64_t(q) * kVanillaRawBakedQuadBytes;
            dictBuckets[q] = static_cast<uint8_t>(ClassifyDirection(quad));
        }

        if (faceCount <= faceBucketsStack.size()) {
            faceBuckets = faceBucketsStack.data();
        } else {
            thread_local std::vector<uint8_t> faceBucketsHeap;
            faceBucketsHeap.resize(faceCount);
            faceBuckets = faceBucketsHeap.data();
        }
    }

    const bool quantizeBounds = layout == LUCIORA_GPU_TERRAIN_LAYOUT_VANILLA_SLIM;
    for (uint32_t f = 0u; f < faceCount; ++f) {
        const uint8_t* face = src + uint64_t(f) * kVanillaRawHeaderBytes;
        const uint32_t bakedIndex = ReadU32(face + 20u);
        if (bakedIndex >= dictCount) return false;
        const uint8_t* quad = dict + uint64_t(bakedIndex) * kVanillaRawBakedQuadBytes;
        uint32_t packedPos = ReadU32(face + 0u);
        for (uint32_t axis = 0u; axis < 3u; ++axis) {
            const float grid = (static_cast<float>(packedPos & 255u) - 7.0f) / 15.0f;
            packedPos >>= 8u;
            for (uint32_t corner = 0u; corner < 4u; ++corner) {
                const float rawCoord = grid + ReadF32(quad + corner * 32u + axis * 4u);
                const float coord = quantizeBounds
                                        ? (static_cast<float>(QuantizePos(rawCoord)) * kVanillaSlimInvPosScale +
                                           kVanillaSlimOriginBias)
                                        : rawCoord;
                bounds[axis] = std::min(bounds[axis], coord);
                bounds[axis + 3u] = std::max(bounds[axis + 3u], coord);
            }
        }
        if (directional) {
            const uint8_t bucket = dictBuckets[bakedIndex];
            faceBuckets[f] = bucket;
            ++counts[bucket];
        }
    }
    if (!directional) {
        counts[kBucketOther] = faceCount;
    }

    std::array<uint32_t, LUCIORA_BUCKET_COUNT> cursors{};
    outResult = {};
    outResult.struct_size = sizeof(luciora_gpu_pack_terrain_result);
    outResult.packed_bytes = packedBytes;
    std::copy(bounds.begin(), bounds.end(), outResult.bounds);
    uint32_t cursor = 0u;
    for (uint32_t b = 0u; b < LUCIORA_BUCKET_COUNT; ++b) {
        outResult.buckets[b].start_quad = cursor;
        outResult.buckets[b].quad_count = counts[b];
        cursors[b] = cursor;
        cursor += counts[b];
    }

    if (layout == LUCIORA_GPU_TERRAIN_LAYOUT_NATIVE_RAW) {
        outResult.format = LUCIORA_TERRAIN_VANILLA_PACKED;
        if (!directional) {
            std::memcpy(dst, src, static_cast<size_t>(srcBytes));
        } else {
            for (uint32_t f = 0u; f < faceCount; ++f) {
                const uint32_t slot = cursors[faceBuckets[f]]++;
                std::memcpy(dst + uint64_t(slot) * kVanillaRawHeaderBytes,
                            src + uint64_t(f) * kVanillaRawHeaderBytes,
                            kVanillaRawHeaderBytes);
            }
            std::memcpy(dst + headersBytes, dict, static_cast<size_t>(srcBytes - headersBytes));
        }
        return true;
    }

    if (layout == LUCIORA_GPU_TERRAIN_LAYOUT_VANILLA_SLIM) {
        outResult.format = LUCIORA_TERRAIN_VANILLA_SLIM;
        for (uint32_t f = 0u; f < faceCount; ++f) {
            const uint8_t* face = src + uint64_t(f) * kVanillaRawHeaderBytes;
            const uint32_t bakedIndex = ReadU32(face + 20u);
            const uint8_t* quad = dict + uint64_t(bakedIndex) * kVanillaRawBakedQuadBytes;
            const uint32_t slot = directional ? cursors[faceBuckets[f]]++ : f;
            EncodeVanillaSlimQuad(face, quad, extendedColor, dst + uint64_t(slot) * kVanillaSlimQuadBytes);
        }
        return true;
    }

    return false;
} catch (...) {
    return false;
}

}  // namespace luciora
