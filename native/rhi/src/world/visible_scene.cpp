#include <luciora/world/visible_scene.h>
#include <algorithm>
#include <cmath>
#include <limits>

namespace luciora {
namespace {
constexpr uint32_t kMaxId = 1u << 20;
constexpr auto kMaxVertex = std::numeric_limits<int32_t>::max();
constexpr auto kMaxOffset = std::numeric_limits<uint32_t>::max();

// Each nonempty physical span contributes a nonzero three-bit facing code.
// The compact source can permute facings on every upload.
uint32_t PhysicalOrder(const luciora_terrain_layer_desc& layer) noexcept {
    uint32_t order = 0;
    uint32_t cursor = 0;
    for (uint32_t i = 0; i < LUCIORA_BUCKET_COUNT && cursor < layer.face_count; ++i) {
        for (uint32_t j = 0; j < LUCIORA_BUCKET_COUNT; ++j) {
            const auto range = layer.buckets[j];
            if (range.quad_count && range.start_quad == cursor) {
                order |= (j + 1) << (i * 3);
                cursor += range.quad_count;
                break;
            }
        }
    }
    return order;
}
bool Valid(const luciora_terrain_layer_desc& layer) noexcept {
    if (layer.struct_size != sizeof(layer) || !layer.heap_resource_id || layer.layer >= LUCIORA_LAYER_COUNT ||
        !layer.face_count || layer.face_count > kMaxOffset / 6 || layer.format > LUCIORA_TERRAIN_SODIUM_COMPACT) return false;
    // Sodium groups are indexed by facing but need not be in address order.
    uint32_t cursor{};
    for (uint32_t i = 0; i < LUCIORA_BUCKET_COUNT; ++i) {
        const auto range = layer.buckets[i];
        if (!range.quad_count) continue;
        if (range.start_quad > layer.face_count || range.quad_count > layer.face_count - range.start_quad ||
            range.quad_count > layer.face_count - cursor) return false;
        for (uint32_t j = 0; j < i; ++j) {
            const auto prev = layer.buckets[j];
            if (prev.quad_count && range.start_quad < prev.start_quad + prev.quad_count &&
                prev.start_quad < range.start_quad + range.quad_count) return false;
        }
        cursor += range.quad_count;
    }
    if (cursor != layer.face_count) return false;
    if (layer.format == LUCIORA_TERRAIN_VANILLA_PACKED)
        return layer.byte_offset % 16 == 0 && layer.face_texel_offset == layer.byte_offset / 16 &&
               layer.byte_size >= uint64_t(layer.face_count) * 32;
    if (layer.byte_offset % 20 || layer.byte_offset / 20 + uint64_t(layer.face_count) * 4 > kMaxVertex ||
        layer.byte_size != uint64_t(layer.face_count) * 80) return false;
    if (layer.flags & LUCIORA_LAYER_CONSTANT_TAG) return !layer.tag_slice.resource_id;
    return layer.tag_slice.resource_id && layer.tag_slice.byte_offset % 16 == 0 &&
           layer.tag_slice.byte_size == uint64_t(layer.face_count) * 16 &&
           layer.tag_slice.byte_offset <= kMaxOffset && layer.tag_slice.byte_size <= kMaxOffset - layer.tag_slice.byte_offset;
}
}  // namespace

Frustum Frustum::From(const luciora_world_view_desc& view) noexcept {
    float rows[4][4]{};
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x)
            for (int i = 0; i < 4; ++i)
                rows[y][x] += view.projection[i * 4 + y] * view.view_rotation[x * 4 + i];
    Frustum result{};
    // Clip ranges are [-w,w] for x/y and [0,w] for z, including reverse-Z.
    for (int axis = 0; axis < 3; ++axis)
        for (int j = 0; j < 4; ++j) {
            result.Planes[axis * 2][j] = rows[axis][j] + (axis == 2 ? 0.0f : rows[3][j]);
            result.Planes[axis * 2 + 1][j] = rows[3][j] - rows[axis][j];
        }
    return result;
}

void Frustum::Cull(std::span<const FrustumBlock> blocks, std::span<uint32_t> outside) const noexcept {
    for (const auto& block : blocks) {
        std::array<uint32_t, FrustumBlock::Width> mask{};
        for (const auto& plane : Planes) {
            const auto& x = plane[0] < 0 ? block.Min[0] : block.Max[0];
            const auto& y = plane[1] < 0 ? block.Min[1] : block.Max[1];
            const auto& z = plane[2] < 0 ? block.Min[2] : block.Max[2];
            for (size_t i = 0; i < mask.size(); ++i) {
                const float distance = plane[3] + plane[0] * x[i] + plane[1] * y[i] + plane[2] * z[i];
                mask[i] |= uint32_t(distance < -0.001f);
            }
        }
        const auto n = std::min(mask.size(), outside.size());
        std::copy_n(mask.data(), n, outside.data());
        outside = outside.subspan(n);
    }
}

bool Frustum::Intersects(const luciora_terrain_section_desc& section, const luciora_world_view_desc& view) const noexcept {
    for (const auto& plane : Planes) {
        float d = plane[3];
        for (int axis = 0; axis < 3; ++axis) {
            const float origin = float(int64_t(section.origin[axis]) - view.camera_block[axis]) - view.camera_fraction[axis];
            d += plane[axis] * (origin + (plane[axis] >= 0 ? section.max_xyz[axis] : section.min_xyz[axis]));
        }
        if (d < -0.001f) return false;
    }
    return true;
}

uint32_t VisibleScene::Mask(const luciora_terrain_section_desc& section, const luciora_world_view_desc& view) noexcept {
    uint32_t mask = 64;
    for (unsigned axis = 0; axis < 3; ++axis) {
        const double position = double(view.camera_block[axis]) - section.origin[axis] + view.camera_fraction[axis];
        mask |= uint32_t(position >= section.min_xyz[axis]) << (axis * 2);
        mask |= uint32_t(position <= section.max_xyz[axis]) << (axis * 2 + 1);
    }
    return mask;
}

bool VisibleScene::Apply(uint64_t epoch, const luciora_world_view_desc& view, std::span<const uint32_t> removed,
                         std::span<const luciora_terrain_section_desc> updates, std::span<const uint32_t> visible) {
    if (!epoch || view.struct_size != sizeof(view) || visible.size() > kMaxId || updates.size() > kMaxId) return false;
    _visible.clear();
    if (epoch != _epoch) {
        _epoch = epoch;
        _sections.clear();
    }
    for (auto id : removed) {
        if (!id || id > kMaxId) return false;
        if (id < _sections.size()) _sections[id].Desc.layer_count = 0;
    }
    size_t count = _sections.size();
    for (const auto& section : updates) {
        if (!section.section_id || section.section_id > kMaxId || section.struct_size != sizeof(section) ||
            !section.layer_count || section.layer_count > LUCIORA_LAYER_COUNT) return false;
        count = std::max(count, size_t(section.section_id) + 1);
    }
    _sections.resize(count);
    for (const auto& section : updates) {
        auto& resident = _sections[section.section_id];
        for (uint32_t i = 0; i < section.layer_count; ++i) {
            if (!Valid(section.layers[i])) return false;
            resident.Orders[i] = PhysicalOrder(section.layers[i]);
        }
        resident.Desc = section;
    }
    _visible.reserve(visible.size() * LUCIORA_LAYER_COUNT);
    for (const auto id : visible) {
        if (!id || id >= count || !_sections[id].Desc.layer_count) return false;
        const auto& section = _sections[id].Desc;
        const uint32_t mask = Mask(section, view);
        for (uint32_t i = 0; i < section.layer_count; ++i) {
            const auto& layer = section.layers[i];
            const bool directional = layer.layer == LUCIORA_SOLID ||
                                     (layer.layer == LUCIORA_CUTOUT && layer.format == LUCIORA_TERRAIN_SODIUM_COMPACT);
            _visible.push_back({&section, &layer, directional ? mask : 127u, _sections[id].Orders[i]});
        }
    }
    return true;
}

std::span<const VisibleLayer> VisibleScene::Layers() const noexcept { return _visible; }

size_t VisibleScene::Emit(const VisibleLayer& item, uint32_t firstInstance, std::span<TerrainArgument, LUCIORA_BUCKET_COUNT> output) noexcept {
    const auto& layer = *item.Layer;
    size_t count = 0;
    const bool compact = layer.format == LUCIORA_TERRAIN_SODIUM_COMPACT;
    if (layer.index_resource_id) {
        if (!layer.index_count) return 0;
        const auto stride = layer.index_byte_size / layer.index_count;
        if ((stride != 2 && stride != 4) || layer.index_byte_offset % stride || layer.index_byte_offset / stride > kMaxOffset) return 0;
        output[0] = {layer.index_count, 1, uint32_t(layer.index_byte_offset / stride), compact ? int32_t(layer.byte_offset / 20) : 0, firstInstance};
        return 1;
    }
    if (item.Mask == 127) {
        output[0] = {layer.face_count * 6, 1, 0, compact ? int32_t(layer.byte_offset / 20) : 0, firstInstance};
        return 1;
    }
    uint32_t end = 0;
    for (auto order = item.Order; order; order >>= 3) {
        const uint32_t j = (order & 7u) - 1;
        if (!(item.Mask & (1u << j))) continue;
        const auto range = layer.buckets[j];
        if (count && end == range.start_quad) {
            output[count - 1].Count += range.quad_count * 6;
        } else {
            output[count] = {range.quad_count * 6, 1, compact ? 0 : range.start_quad * 6,
                             compact ? int32_t(layer.byte_offset / 20 + range.start_quad * 4) : 0, firstInstance + uint32_t(count)};
            ++count;
        }
        end = range.start_quad + range.quad_count;
    }
    return count;
}

bool VisibleScene::Subdraw(const VisibleLayer& item, int32_t baseVertex, TerrainHeader& header) noexcept {
    const auto& layer = *item.Layer;
    header = {};
    std::copy_n(item.Section->origin, 3, header.Origin);
    header.Visibility = 1.0f;
    header.Face = layer.face_texel_offset;
    header.Baked = layer.baked_texel_offset;
    if (layer.format == LUCIORA_TERRAIN_VANILLA_PACKED) return baseVertex == 0;
    const int64_t delta = int64_t(baseVertex) - int64_t(layer.byte_offset / 20);
    if (baseVertex < 0 || delta < 0 || delta % 4 || uint64_t(delta) >= uint64_t(layer.face_count) * 4) return false;
    header.BaseVertex = uint32_t(baseVertex);
    if (layer.flags & LUCIORA_LAYER_CONSTANT_TAG) {
        header.TagByteOffset = kMaxOffset;
        std::copy_n(layer.constant_tag, 4, header.Constant);
    } else {
        header.TagByteOffset = uint32_t(layer.tag_slice.byte_offset + uint64_t(delta) * 4);
    }
    return true;
}
}  // namespace luciora
