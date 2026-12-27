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
    uint8_t* outColorWord = dst + 64u;
    for (uint32_t corner = 0u; corner < 4u; ++corner) {
        WriteU32(outColorWord + corner * 4u, packedColors[corner]);
    }
}

void EncodeTitanHotAndColdQuad(const uint8_t* face,
                               const uint8_t* quad,
                               uint32_t bakedIndex,
                               bool extendedColor,
                               uint8_t* hotDst,
                               uint8_t* coldDst,
                               std::array<uint16_t, 3>& outMinQ,
                               std::array<uint16_t, 3>& outMaxQ) noexcept {
    const uint32_t ax = ReadU32(face + 0u);
    const uint32_t ay = ReadU32(face + 4u);
    const uint32_t az = ReadU32(face + 8u);
    const uint32_t aw = ReadU32(face + 12u);
    const uint32_t bx = ReadU32(face + 16u);
    const uint32_t bz = ReadU32(face + 24u);
    const uint32_t bw = ReadU32(face + 28u);

    const float gx = (static_cast<float>(ax & 255u) - 7.0f) / 15.0f;
    const float gy = (static_cast<float>((ax >> 8u) & 255u) - 7.0f) / 15.0f;
    const float gz = (static_cast<float>((ax >> 16u) & 255u) - 7.0f) / 15.0f;

    // Strip vanilla cardinal lighting (a.z) from hot baseColor so Titan shades physically,
    // while storing the exact per-quad cardinal shade ratio in cold.x[24..31] for lossless 0B LDR fallback.
    const uint32_t baseA = extendedColor ? (ay & 255u) : 255u;
    const uint32_t baseR = (ay >> 8u) & 255u;
    const uint32_t baseG = (ay >> 16u) & 255u;
    const uint32_t baseB = (ay >> 24u) & 255u;
    const uint32_t baseColorRgba8 = baseR | (baseG << 8u) | (baseB << 16u) | (baseA << 24u);

    uint32_t sumAz = 0u;
    uint32_t sumBw = 0u;
    for (uint32_t c = 0u; c < 4u; ++c) {
        sumAz += (az >> (8u * c)) & 255u;
        sumBw += (bw >> (8u * c)) & 255u;
    }
    const uint32_t coldAo = (sumBw == 0u && sumAz != 0u) ? az : bw;
    const uint32_t shadeByte =
        sumBw > 0u
            ? std::min<uint32_t>(255u, static_cast<uint32_t>(std::lround(static_cast<double>(sumAz) * 255.0 / static_cast<double>(sumBw))))
            : 255u;
    const uint32_t coldMeta = (bz & 0x00FFFFFFu) | (shadeByte << 24u);

    const std::array<uint16_t, 4> meta16{
        static_cast<uint16_t>(bakedIndex & 0xFFFFu),
        static_cast<uint16_t>((bakedIndex >> 16u) & 0xFFFFu),
        static_cast<uint16_t>(baseColorRgba8 & 0xFFFFu),
        static_cast<uint16_t>((baseColorRgba8 >> 16u) & 0xFFFFu)};

    outMinQ = {65535u, 65535u, 65535u};
    outMaxQ = {0u, 0u, 0u};
    for (uint32_t corner = 0u; corner < 4u; ++corner) {
        const uint8_t* v = quad + corner * 32u;
        const uint16_t qx = QuantizePos(gx + ReadF32(v + 0u));
        const uint16_t qy = QuantizePos(gy + ReadF32(v + 4u));
        const uint16_t qz = QuantizePos(gz + ReadF32(v + 8u));
        outMinQ[0] = std::min(outMinQ[0], qx);
        outMinQ[1] = std::min(outMinQ[1], qy);
        outMinQ[2] = std::min(outMinQ[2], qz);
        outMaxQ[0] = std::max(outMaxQ[0], qx);
        outMaxQ[1] = std::max(outMaxQ[1], qy);
        outMaxQ[2] = std::max(outMaxQ[2], qz);

        uint8_t* outCorner = hotDst + corner * 8u;
        WriteU32(outCorner + 0u, static_cast<uint32_t>(qx) | (static_cast<uint32_t>(qy) << 16u));
        WriteU32(outCorner + 4u, static_cast<uint32_t>(qz) | (static_cast<uint32_t>(meta16[corner]) << 16u));
    }

    WriteU32(coldDst + 0u, coldMeta);
    WriteU32(coldDst + 4u, coldAo);
    WriteU32(coldDst + 8u, aw);
    WriteU32(coldDst + 12u, bx);
}

void EncodeTitanDictQuad(const uint8_t* quad, bool extendedColor, uint8_t* dst) noexcept {
    // Preserve native IEEE float32 UVs (zero quantization loss even on 16k atlases) + optional FRAPI corner tint.
    for (uint32_t corner = 0u; corner < 4u; ++corner) {
        const uint8_t* v = quad + corner * 32u;
        WriteU32(dst + corner * 8u + 0u, ReadU32(v + 12u));
        WriteU32(dst + corner * 8u + 4u, ReadU32(v + 16u));
        WriteU32(dst + 32u + corner * 4u, extendedColor ? ReadU32(v + 20u) : 0xFFFFFFFFu);
    }
}

void WriteTitanClusterEntry(uint8_t* dst,
                            const std::array<uint16_t, 3>& minQ,
                            const std::array<uint16_t, 3>& maxQ,
                            uint32_t startQuad,
                            uint32_t quadCount,
                            uint32_t bucket) noexcept {
    const uint32_t packedMeta = (startQuad & 0xFFFFFu) |
                                (((quadCount - 1u) & 0x3Fu) << 20u) |
                                ((bucket & 0x3Fu) << 26u);
    WriteU32(dst + 0u, static_cast<uint32_t>(minQ[0]) | (static_cast<uint32_t>(minQ[1]) << 16u));
    WriteU32(dst + 4u, static_cast<uint32_t>(minQ[2]) | (static_cast<uint32_t>(maxQ[0]) << 16u));
    WriteU32(dst + 8u, static_cast<uint32_t>(maxQ[1]) | (static_cast<uint32_t>(maxQ[2]) << 16u));
    WriteU32(dst + 12u, packedMeta);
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
        case LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA:
            if (faceCount > kTitanMaxFacesPerLayer) return false;
            outPackedBytes = uint64_t(faceCount) * (kTitanHotQuadBytes + kTitanColdQuadBytes) +
                             uint64_t(dictCount) * kTitanDictQuadBytes +
                             uint64_t(TitanMaxClusters(layer, faceCount)) * kTitanClusterEntryBytes;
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

    const bool quantizeBounds = layout == LUCIORA_GPU_TERRAIN_LAYOUT_VANILLA_SLIM ||
                                layout == LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA;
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

    if (layout == LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA) {
        outResult.format = LUCIORA_TERRAIN_TITAN_CLUSTER_SOA;
        const uint64_t hotBytes = uint64_t(faceCount) * kTitanHotQuadBytes;
        const uint64_t coldBytes = uint64_t(faceCount) * kTitanColdQuadBytes;
        const uint64_t dictBytes = uint64_t(dictCount) * kTitanDictQuadBytes;
        uint8_t* hotBase = dst;
        uint8_t* coldBase = dst + hotBytes;
        uint8_t* dictBase = coldBase + coldBytes;
        uint8_t* clusterBase = dictBase + dictBytes;

        thread_local std::vector<std::array<uint16_t, 3>> quadMins;
        thread_local std::vector<std::array<uint16_t, 3>> quadMaxs;
        quadMins.resize(faceCount);
        quadMaxs.resize(faceCount);

        for (uint32_t f = 0u; f < faceCount; ++f) {
            const uint8_t* face = src + uint64_t(f) * kVanillaRawHeaderBytes;
            const uint32_t bakedIndex = ReadU32(face + 20u);
            const uint8_t* quad = dict + uint64_t(bakedIndex) * kVanillaRawBakedQuadBytes;
            const uint32_t slot = directional ? cursors[faceBuckets[f]]++ : f;
            EncodeTitanHotAndColdQuad(
                face, quad, bakedIndex, extendedColor,
                hotBase + uint64_t(slot) * kTitanHotQuadBytes,
                coldBase + uint64_t(slot) * kTitanColdQuadBytes,
                quadMins[slot], quadMaxs[slot]);
        }
        for (uint32_t q = 0u; q < dictCount; ++q) {
            EncodeTitanDictQuad(
                dict + uint64_t(q) * kVanillaRawBakedQuadBytes,
                extendedColor,
                dictBase + uint64_t(q) * kTitanDictQuadBytes);
        }

        uint32_t clusterCount = 0u;
        for (uint32_t b = 0u; b < LUCIORA_BUCKET_COUNT; ++b) {
            const uint32_t bucketStart = outResult.buckets[b].start_quad;
            const uint32_t bucketCount = outResult.buckets[b].quad_count;
            uint32_t offset = 0u;
            while (offset < bucketCount) {
                const uint32_t count = std::min(kTitanClusterSize, bucketCount - offset);
                std::array<uint16_t, 3> minQ{65535u, 65535u, 65535u};
                std::array<uint16_t, 3> maxQ{0u, 0u, 0u};
                for (uint32_t i = 0u; i < count; ++i) {
                    const uint32_t s = bucketStart + offset + i;
                    for (uint32_t a = 0u; a < 3u; ++a) {
                        minQ[a] = std::min(minQ[a], quadMins[s][a]);
                        maxQ[a] = std::max(maxQ[a], quadMaxs[s][a]);
                    }
                }
                WriteTitanClusterEntry(
                    clusterBase + uint64_t(clusterCount) * kTitanClusterEntryBytes,
                    minQ, maxQ, bucketStart + offset, count, b);
                ++clusterCount;
                offset += count;
            }
        }
        outResult.packed_bytes = hotBytes + coldBytes + dictBytes + uint64_t(clusterCount) * kTitanClusterEntryBytes;
        return outResult.packed_bytes <= dstCapacity;
    }

    return false;
} catch (...) {
    return false;
}

}  // namespace luciora
