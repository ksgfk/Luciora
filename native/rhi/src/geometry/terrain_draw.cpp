#include <luciora/geometry/terrain_draw.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>
#include <span>
#include <string_view>

#include <Eigen/LU>
#include <radray/logger.h>
#include <radray/types.h>

namespace luciora {
bool SelectTerrainSubmission(uint32_t flags, const radray::gpu::GpuDeviceCapabilities& caps, bool& indirect) {
    indirect = false;
    if (flags > LUCIORA_GPU_RENDERER_INDIRECT) {
        RADRAY_ERR_LOG("Unknown or mutually exclusive terrain submission flags: {}", flags);
        return false;
    }
    const std::string_view reason = !caps.Features.IndirectDraw             ? "indirect draws unsupported"
                                    : !caps.Features.IndirectFirstInstance  ? "nonzero indirect firstInstance unsupported"
                                    : caps.Limits.MaxDrawIndirectCount <= 1 ? "native multi-record indirect unsupported"
                                                                            : "";
    indirect = flags != LUCIORA_GPU_RENDERER_DIRECT && reason.empty();
    if (flags == LUCIORA_GPU_RENDERER_INDIRECT && !indirect) {
        RADRAY_ERR_LOG("Terrain indirect submission unavailable: {}", reason);
        return false;
    }
    RADRAY_INFO_LOG(
        "Terrain submission requested={} actual={} indirect={} first_instance={} max_native_records={} fallback={}",
        flags == LUCIORA_GPU_RENDERER_DIRECT ? "direct" : flags == LUCIORA_GPU_RENDERER_INDIRECT ? "indirect"
                                                                                                 : "auto",
        indirect ? "indirect" : "direct",
        caps.Features.IndirectDraw,
        caps.Features.IndirectFirstInstance,
        caps.Limits.MaxDrawIndirectCount,
        flags == 0 && !indirect ? reason : std::string_view{"none"});
    return true;
}

namespace {
uint32_t QuadFace(std::span<const uint8_t> groups, uint32_t quad) noexcept {
    const uint32_t bit = quad * 3;
    uint32_t word = groups[bit / 8];
    if (bit % 8 > 5) word |= uint32_t(groups[bit / 8 + 1]) << 8;
    return (word >> (bit % 8)) & 7u;
}
}  // namespace

uint32_t CutoutIndexCount(const TerrainMeshLayout& layout, uint32_t directions) noexcept {
    uint32_t count = 0;
    for (uint32_t g = 0; g < 7; ++g)
        if (directions & (1u << g)) count += layout.FaceQuads[g] * 6u;
    return count;
}

bool WriteCutoutIndices(std::span<radray::byte> output, const TerrainMeshLayout& layout, uint32_t directions) noexcept {
    if (!layout.CutoutFaces || layout.VertexCount > 65536 || output.size() != CutoutIndexCount(layout, directions) * sizeof(uint16_t)) return false;
    size_t offset = 0;
    for (uint32_t q = 0; q < layout.VertexCount / 4; ++q) {
        if (!(directions & (1u << QuadFace(layout.OriginalQuadGroups, q)))) continue;
        const auto v = uint16_t(q * 4);
        const radray::array<uint16_t, 6> indices{v, uint16_t(v + 1), uint16_t(v + 2), uint16_t(v + 2), uint16_t(v + 3), v};
        std::memcpy(output.data() + offset, indices.data(), sizeof(indices));
        offset += sizeof(indices);
    }
    return true;
}

bool BuildPreanalyzedTerrainMeshLayout(
    const luciora_gpu_terrain_mesh_layout& source,
    uint32_t vertexCount,
    luciora_gpu_material_mode layer,
    TerrainMeshLayout& layout) {
    const bool ordered = (source.flags & LUCIORA_GPU_TERRAIN_LAYOUT_ORDERED_RANGES) != 0;
    const uint32_t faces = (source.flags & ~LUCIORA_GPU_TERRAIN_LAYOUT_INTRINSIC) >> 8;
    const uint32_t coverage = source.flags & (LUCIORA_GPU_TERRAIN_LAYOUT_HAS_FILTERS | LUCIORA_GPU_TERRAIN_LAYOUT_HAS_BLOCKERS);
    const bool packed = (source.flags & LUCIORA_GPU_TERRAIN_LAYOUT_PACKED) != 0;
    if ((ordered && ((layer != LUCIORA_GPU_MATERIAL_CUTOUT && !(packed && layer == LUCIORA_GPU_MATERIAL_OPAQUE)) || (faces >> 21))) || (!ordered && faces) ||
        ((source.flags & LUCIORA_GPU_TERRAIN_LAYOUT_COMPACT_POSITION) && layer == LUCIORA_GPU_MATERIAL_TRANSLUCENT) || layer > LUCIORA_GPU_MATERIAL_TRANSLUCENT || vertexCount % 4 || vertexCount > 1048576 ||
        (packed ? (source.packed_bytes < uint64_t(vertexCount) * 8 || (source.packed_bytes - vertexCount * 8) % 128 ||
                   source.flags & LUCIORA_GPU_TERRAIN_LAYOUT_COMPACT_POSITION)
                : source.packed_bytes != 0) ||
        (coverage && (layer == LUCIORA_GPU_MATERIAL_OPAQUE || !packed)) || (!packed && (source.flags & LUCIORA_GPU_TERRAIN_LAYOUT_INTRINSIC))) {
        RADRAY_ERR_LOG("Invalid preanalyzed terrain mesh layout header");
        return false;
    }
    const uint64_t expectedQuads = vertexCount / 4;
    uint64_t totalQuads = 0;
    for (uint32_t g = 0; g < 7; ++g) {
        if (layer == LUCIORA_GPU_MATERIAL_TRANSLUCENT && g < 6 && source.group_quad_counts[g] != 0) {
            RADRAY_ERR_LOG("Preanalyzed translucent mesh cannot use directional groups");
            return false;
        }
        totalQuads += source.group_quad_counts[g];
    }
    if (totalQuads != expectedQuads) {
        RADRAY_ERR_LOG("Preanalyzed terrain quad count mismatch: sum={} expected={}", totalQuads, expectedQuads);
        return false;
    }
    layout = {};
    layout.VertexCount = vertexCount;
    layout.Layer = layer;
    layout.SourceOrdered = ordered;
    layout.Intrinsic = (source.flags & LUCIORA_GPU_TERRAIN_LAYOUT_INTRINSIC) != 0;
    layout.Filters = packed && layer != LUCIORA_GPU_MATERIAL_OPAQUE && (!coverage || (coverage & LUCIORA_GPU_TERRAIN_LAYOUT_HAS_FILTERS));
    layout.Blockers = coverage ? (coverage & LUCIORA_GPU_TERRAIN_LAYOUT_HAS_BLOCKERS) != 0 : layer != LUCIORA_GPU_MATERIAL_TRANSLUCENT;
    layout.Minimum.fill(std::numeric_limits<double>::infinity());
    layout.Maximum.fill(-std::numeric_limits<double>::infinity());
    const bool finiteFlag = (source.flags & LUCIORA_GPU_TERRAIN_LAYOUT_FINITE_BOUNDS) != 0;
    if (finiteFlag) {
        if (!vertexCount) {
            RADRAY_ERR_LOG("Preanalyzed empty terrain mesh cannot declare finite bounds");
            return false;
        }
        for (uint32_t a = 0; a < 3; ++a) {
            if (!std::isfinite(source.minimum[a]) || !std::isfinite(source.maximum[a]) || source.minimum[a] > source.maximum[a]) {
                RADRAY_ERR_LOG("Preanalyzed terrain mesh bounds are invalid");
                return false;
            }
            layout.Minimum[a] = source.minimum[a];
            layout.Maximum[a] = source.maximum[a];
        }
        layout.FiniteBounds = true;
    }
    uint32_t first = 0;
    for (uint32_t g = 0; g < 7; ++g) {
        const uint32_t quads = source.group_quad_counts[g];
        if (quads) {
            const uint32_t face = ordered ? (faces >> (3 * g)) & 7u : g;
            if (face > 6) return false;
            layout.GroupBits[face] |= 1u << layout.Ranges.size();
            layout.Ranges.push_back({first, quads * 6, 0});
        }
        first += quads * 6;
    }
    const bool needsWireframeGroups = !ordered && layer != LUCIORA_GPU_MATERIAL_TRANSLUCENT && layout.Ranges.size() > 1;
    const bool hasWireframeFlag = (source.flags & LUCIORA_GPU_TERRAIN_LAYOUT_WIREFRAME_GROUPS) != 0;
    layout.CutoutFaces = (source.flags & LUCIORA_GPU_TERRAIN_LAYOUT_CUTOUT_FACES) != 0;
    if (layout.CutoutFaces && (layer != LUCIORA_GPU_MATERIAL_CUTOUT || vertexCount > 65536 || hasWireframeFlag))
        return false;
    if (needsWireframeGroups || layout.CutoutFaces) {
        const uint64_t expectedBytes = (totalQuads * 3 + 7) / 8;
        if ((!hasWireframeFlag && !layout.CutoutFaces) || !source.original_quad_groups || source.original_quad_groups_bytes != expectedBytes) {
            RADRAY_ERR_LOG("Preanalyzed multi-group terrain mesh missing valid wireframe groups");
            return false;
        }
        layout.OriginalQuadGroups.assign(source.original_quad_groups, source.original_quad_groups + expectedBytes);
        if (layout.CutoutFaces) {
            if (!ordered && (layout.Ranges.size() != 1 || !layout.GroupBits[6])) return false;
            for (uint32_t q = 0; q < totalQuads; ++q) {
                const uint32_t face = QuadFace(layout.OriginalQuadGroups, q);
                if (face >= 7) return false;
                ++layout.FaceQuads[face];
            }
        }
    } else if (hasWireframeFlag || source.original_quad_groups || source.original_quad_groups_bytes) {
        RADRAY_ERR_LOG("Unexpected wireframe group payload on single-group or translucent terrain mesh");
        return false;
    }
    return true;
}

namespace {
template <class Index>
bool WriteQuadStream(std::span<radray::byte> destination, uint32_t vertexCount) noexcept {
    if (vertexCount % 4 || destination.size() != uint64_t(vertexCount / 4) * 6 * sizeof(Index)) return false;
    for (uint32_t q = 0; q < vertexCount / 4; ++q) {
        const uint32_t v = q * 4;
        const radray::array<Index, 6> quad{Index(v), Index(v + 1), Index(v + 2), Index(v + 2), Index(v + 3), Index(v)};
        std::memcpy(destination.data() + size_t(q) * sizeof(quad), quad.data(), sizeof(quad));
    }
    return true;
}
}  // namespace

bool WriteQuadIndices(std::span<radray::byte> destination, uint32_t vertexCount, uint32_t indexStride) noexcept {
    if (indexStride == 2 && vertexCount <= uint32_t{UINT16_MAX} + 1) return WriteQuadStream<uint16_t>(destination, vertexCount);
    return indexStride == 4 && WriteQuadStream<uint32_t>(destination, vertexCount);
}

namespace {
template <class Visitor>
bool VisitGroupedQuads(const TerrainMeshLayout& layout, Visitor visit) noexcept {
    const size_t quads = layout.VertexCount / 4;
    if (layout.OriginalQuadGroups.size() != (quads * 3 + 7) / 8) return false;
    radray::array<uint32_t, 7> positions{};
    for (uint32_t g = 0; g < 7; ++g) {
        if (layout.GroupBits[g]) {
            const auto bit = layout.GroupBits[g];
            const auto range = std::countr_zero(bit);
            if ((bit & (bit - 1)) || size_t(range) >= layout.Ranges.size() || layout.Ranges[range].First % 6) return false;
            positions[g] = layout.Ranges[range].First / 6;
        }
    }
    for (size_t q = 0; q < quads; ++q) {
        const size_t bit = q * 3;
        const size_t byte = bit / 8;
        const auto shift = uint32_t(bit % 8);
        uint32_t packed = layout.OriginalQuadGroups[byte];
        if (shift > 5) packed |= uint32_t(layout.OriginalQuadGroups[byte + 1]) << 8;
        const auto group = (packed >> shift) & 7u;
        if (group >= 7 || !layout.GroupBits[group]) return false;
        const auto& range = layout.Ranges[std::countr_zero(layout.GroupBits[group])];
        if (positions[group] >= quads || positions[group] >= (uint64_t(range.First) + range.Count) / 6 ||
            !visit(uint32_t(q), positions[group]++, layout.GroupBits[group])) return false;
    }
    return true;
}
}  // namespace

bool WriteOriginalQuadMap(std::span<uint32_t> destination, const TerrainMeshLayout& layout) noexcept {
    if (layout.VertexCount % 4 || destination.size() != layout.VertexCount / 4) return false;
    if (layout.SourceOrdered || layout.Ranges.size() <= 1) {
        std::iota(destination.begin(), destination.end(), 0u);
        return true;
    }
    return VisitGroupedQuads(layout, [&](uint32_t original, uint32_t packed, uint32_t) {
        destination[packed] = original;
        return true;
    });
}

bool WriteWireframeIndices(std::span<radray::byte> destination, const TerrainMeshLayout& layout, uint32_t mask) noexcept {
    if (layout.Ranges.size() > 7 || layout.VertexCount % 4 || layout.Layer == LUCIORA_GPU_MATERIAL_TRANSLUCENT ||
        (mask & ~((1u << layout.Ranges.size()) - 1))) return false;
    uint64_t count = 0;
    for (size_t n = 0; n < layout.Ranges.size(); ++n) {
        if (mask & (1u << n)) count += layout.Ranges[n].Count;
    }
    if (destination.size() != count * 4) return false;
    if (!count) return true;
    if (layout.Ranges.size() <= 1) return WriteQuadIndices(destination, layout.VertexCount);
    if (layout.SourceOrdered) {
        size_t cursor = 0;
        for (size_t r = 0; r < layout.Ranges.size(); ++r) {
            if (!(mask & (1u << r))) continue;
            const auto& range = layout.Ranges[r];
            for (uint32_t i = 0; i < range.Count / 6; ++i) {
                const uint32_t v = (range.First / 6 + i) * 4;
                const radray::array<uint32_t, 6> quad{v, v + 1, v + 2, v + 2, v + 3, v};
                std::memcpy(destination.data() + cursor, quad.data(), sizeof(quad));
                cursor += sizeof(quad);
            }
        }
        return cursor == destination.size();
    }
    size_t output = 0;
    return VisitGroupedQuads(layout, [&](uint32_t, uint32_t packed, uint32_t groupBit) {
               if (!(groupBit & mask)) return true;
               if (output + 24 > destination.size()) return false;
               const auto v = packed * 4;
               const radray::array<uint32_t, 6> quad{v, v + 1, v + 2, v + 2, v + 3, v};
               std::memcpy(destination.data() + output, quad.data(), 24);
               output += 24;
               return true;
           }) &&
           output == destination.size();
}

bool WriteLineIndices(std::span<radray::byte> destination, uint32_t vertexCount) noexcept {
    if (vertexCount % 4 || destination.size() != uint64_t(vertexCount / 4) * 24) return false;
    for (uint32_t q = 0; q < vertexCount / 4; ++q) {
        const uint32_t v = q * 4;
        const radray::array<uint32_t, 6> line{v, v + 1, v + 2, v + 3, v + 2, v + 1};
        std::memcpy(destination.data() + size_t(q) * 24, line.data(), 24);
    }
    return true;
}

TerrainEye ComputeTerrainEye(const luciora_gpu_terrain_view_desc& frame) noexcept {
    const Eigen::Matrix4f matrix = Eigen::Map<const Eigen::Matrix4f>(frame.projection) * Eigen::Map<const Eigen::Matrix4f>(frame.view);
    if (!matrix.allFinite()) return {};
    const Eigen::FullPivLU<Eigen::Matrix4f> inverse(matrix);
    if (!inverse.isInvertible()) return {};
    const Eigen::Vector4f point = inverse.solve(Eigen::Vector4f(0, 0, 1, 0));
    if (!point.allFinite() || std::abs(point.w()) <= 1e-8f) return {};
    const auto eye = (point / point.w()).eval();
    return {{{eye.x(), eye.y(), eye.z()}}, true};
}

uint32_t TerrainVisibleMask(
    const TerrainMeshLayout& layout,
    const TerrainEye& eye,
    const luciora_gpu_terrain_view_desc& frame,
    std::span<const luciora_gpu_instance> instances) noexcept {
    const uint32_t full = (1u << layout.Ranges.size()) - 1;
    if (layout.Layer == LUCIORA_GPU_MATERIAL_TRANSLUCENT || !layout.FiniteBounds || !eye.Valid) return full;
    uint32_t mask = layout.GroupBits[6];
    for (const auto& instance : instances) {
        radray::array<double, 3> position;
        for (uint32_t a = 0; a < 3; ++a) {
            position[a] = double(int64_t(frame.camera_block[a]) - int64_t(instance.origin[a])) + frame.camera_fraction[a] + eye.Offset[a];
            if (!std::isfinite(position[a])) return full;
            if (position[a] >= layout.Minimum[a] - 0.001) mask |= layout.GroupBits[a * 2];
            if (position[a] <= layout.Maximum[a] + 0.001) mask |= layout.GroupBits[a * 2 + 1];
        }
        if (mask == full) break;
    }
    return mask;
}
}  // namespace luciora
