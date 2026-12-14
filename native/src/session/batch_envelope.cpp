#include <luciora/session/batch_envelope.h>

#include <bit>

#include <climits>
#include <cmath>
#include <cstring>
#include <iterator>
#include <span>

namespace luciora {
namespace {
template <class T>
bool ValidArray(const T* data, uint64_t count, uint64_t limit) {
    return count <= limit && count <= PTRDIFF_MAX / sizeof(T) && (!count || data);
}

template <class T>
T* Copy(std::pmr::memory_resource& arena, const T* data, size_t count, size_t alignment = alignof(T)) {
    if (!count) return nullptr;
    auto* copy = static_cast<T*>(arena.allocate(count * sizeof(T), alignment));
    std::memcpy(copy, data, count * sizeof(T));
    return copy;
}

bool ValidVolumeDetail(const lc_world_volume& volume, const uint32_t* data, const lc_water_section* water) {
    // 256 rows, at most 4096 profile references, at most 255 boxes per profile.
    constexpr auto kMaterialWords = 6u * 3;
    constexpr auto kMaxTable = (1u << 14) * kMaterialWords;
    constexpr auto kMaxBubbles = 37u * 37u * 37u;
    constexpr auto kLimit = kMaxBubbles + 343u * (256u + 4096u * 257u + 4096u) + 27u * 4096 + kMaxTable;
    if (!ValidArray(data, volume.detail_words, kLimit) || volume.reflection_mask >> 27) return false;
    const auto begin = (sizeof(volume) + volume.water_count * sizeof(lc_water_section)) / sizeof(uint32_t);
    const auto samples = uint32_t(std::popcount(volume.reflection_mask)) * 4096;
    if (samples > volume.detail_words) return false;
    auto size = volume.detail_words;
    if (samples) {
        if (volume.reflection_base < begin || volume.reflection_base - begin > size - samples) return false;
        size = uint32_t(volume.reflection_base - begin);
        const auto table = volume.detail_words - size - samples;
        if (table > kMaxTable || table % kMaterialWords) return false;
    } else if (volume.reflection_base) {
        return false;
    }
    if (volume.bubble_count > size || volume.bubble_count > kMaxBubbles) return false;
    size -= volume.bubble_count;
    for (uint32_t i = 0; i < volume.bubble_count; ++i) {
        const auto cell = data[size + i];
        const auto x = cell & 127;
        const auto z = (cell >> 7) & 127;
        const auto y = (cell >> 14) & 127;
        if (cell >> 22 || x >= 112 || z >= 112 || y >= 112) return false;
        const auto slot = volume.water_index[x / 16 + 7 * (z / 16 + 7 * (y / 16))];
        if (!slot) return false;
        const auto stripe = 2 * ((x & 15) + (z & 15) * 16) + ((y >> 3) & 1);
        if (!((water[slot - 1].levels[stripe] >> (4 * (y & 7))) & 15)) return false;
    }
    // A mixed water tile must fit before the bubble and reflection tables, even
    // when no opaque shape records are present in the section.
    for (uint32_t index = 0; index < volume.water_count; ++index) {
        const auto& section = water[index];
        for (uint32_t word = 0; word < 4; ++word) {
            auto bits = section.optics_mode[word];
            while (bits) {
                const auto shift = uint32_t(std::countr_zero(bits)) & ~1u;
                const auto mode = (bits >> shift) & 3u;
                const auto count = mode == 3 ? 64u : 4u * mode;
                const auto offset = section.optics[16 * word + shift / 2];
                if (offset < begin || offset - begin + count > size) return false;
                bits &= ~(3u << shift);
            }
        }
    }
    for (const auto offset : volume.detail_offset) {
        if (!offset) continue;
        if (offset < begin || offset - begin + 256 > size) return false;
        const auto available = size - (offset - begin);
        const auto* section = data + (offset - begin);
        uint32_t cursor = 256;
        for (uint32_t row : std::span(section, 256)) {
            if (!row) continue;
            if ((row >> 16) != cursor) return false;
            cursor += uint32_t(std::popcount(row & 0xffffu));
        }
        if (cursor == 256 || cursor > available) return false;
        for (uint32_t i = 256; i < cursor; ++i) {
            const auto profile = section[i];
            if (profile < cursor || profile >= available) return false;
            const auto boxes = section[profile] >> 24;
            if (!boxes || boxes >= available - profile) return false;
        }
    }
    return true;
}

bool ValidView(const lc_terrain_view_desc& view) {
    if (view.struct_size != sizeof(view) ||
        !ValidArray(view.indices, view.index_count, 65536) || !ValidArray(view.meshes, view.mesh_count, 65536) ||
        !ValidArray(view.removed_meshes, view.removed_mesh_count, 1048576) ||
        !ValidArray(view.visible, view.visible_count, 1048576) || !ValidArray(view.instances, view.instance_count, 1048576)) {
        return false;
    }
    const bool pooled = (view.flags & LC_FRAME_INSTANCE_POOL) != 0;
    if (view.instance_reserved || (pooled
                                       ? (view.instance_capacity > 1048576 || !ValidArray(view.instance_slots, view.instance_count, 1048576))
                                       : (view.instance_slots || view.instance_capacity || view.instance_base_version))) {
        return false;
    }
    return true;
}

void CopyView(std::pmr::memory_resource& arena, lc_terrain_view_desc& view) {
    if (view.flags & LC_FRAME_INSTANCE_POOL) view.instance_slots = Copy(arena, view.instance_slots, view.instance_count);
    auto* meshes = Copy(arena, view.meshes, view.mesh_count);
    view.meshes = meshes;
    for (auto& mesh : std::span(meshes, view.mesh_count)) {
        if (mesh.vertices && mesh.vertex_count && mesh.vertex_count <= 1048576) {
            const bool packed = mesh.layout && (mesh.layout->flags & LC_TERRAIN_LAYOUT_PACKED);
            const size_t bytes = packed ? mesh.layout->packed_bytes : size_t(mesh.vertex_count) * (mesh.layout && (mesh.layout->flags & LC_TERRAIN_LAYOUT_COMPACT_POSITION) ? 24 : 28);
            mesh.vertices = bytes <= (256u << 20) ? Copy(arena, static_cast<const radray::byte*>(mesh.vertices), bytes, 8) : nullptr;
        } else {
            mesh.vertices = nullptr;
        }
        if (mesh.layout) {
            auto* layout = Copy(arena, mesh.layout, 1);
            const uint64_t maxWf = (uint64_t(mesh.vertex_count / 4) * 3 + 7) / 8;
            if (layout->original_quad_groups && layout->original_quad_groups_bytes <= maxWf) {
                layout->original_quad_groups = Copy(arena, layout->original_quad_groups, layout->original_quad_groups_bytes);
            } else if (layout->original_quad_groups_bytes > maxWf) {
                layout->original_quad_groups = nullptr;
            }
            mesh.layout = layout;
        }
    }
    auto* indices = Copy(arena, view.indices, view.index_count);
    view.indices = indices;
    for (auto& update : std::span(indices, view.index_count)) {
        if (update.indices && update.count <= (16u << 20) && (update.index_stride == 0 || update.index_stride == 2 || update.index_stride == 4)) {
            update.indices = Copy(arena, static_cast<const radray::byte*>(update.indices), size_t(update.count) * (update.index_stride == 2 ? 2 : 4), 4);
        } else {
            update.indices = nullptr;
        }
    }
    view.removed_meshes = Copy(arena, view.removed_meshes, view.removed_mesh_count);
    const size_t visibleStride = sizeof(lc_visible_item) + ((view.flags & LC_FRAME_TERRAIN_VISIBLE_IDS) ? sizeof(lc_terrain_draw_ids) : 0);
    view.visible = reinterpret_cast<const lc_visible_item*>(Copy(arena, reinterpret_cast<const radray::byte*>(view.visible),
                                                                 visibleStride * view.visible_count, alignof(lc_visible_item)));
    view.instances = Copy(arena, view.instances, view.instance_count);
}

bool ValidBindings(const lc_world_bindings& bindings) {
    return ValidArray(bindings.entries, bindings.count, 256) &&
           ValidArray(bindings.push, bindings.push_bytes, 65536) && bindings.push_bytes % 4 == 0;
}

void CopyBindings(std::pmr::memory_resource& arena, lc_world_bindings& bindings) {
    bindings.entries = Copy(arena, bindings.entries, bindings.count);
    bindings.push = Copy(arena, bindings.push, bindings.push_bytes, 4);
}

bool ValidWorld(const lc_world_frame_desc& world, const lc_batch_desc& batch) {
    constexpr uint32_t kStages = LC_WORLD_CLEAR | LC_WORLD_SKY | LC_WORLD_MAIN | LC_WORLD_HAS_VIEW_MODEL;
    if (world.struct_size != sizeof(world) || !(world.flags & kStages) || (world.flags & ~kStages) || world.reserved ||
        !world.color.texture || !world.depth.texture ||
        world.area.x < 0 || world.area.y < 0 || !world.area.width || !world.area.height ||
        !ValidArray(world.draws, world.draw_count, 1048576) || !ValidArray(world.instances, world.instance_count, 1048576) ||
        !ValidArray(world.items, world.item_count, 1048576) || !ValidArray(world.parts, world.part_count, 1048576) ||
        !ValidArray(world.lights, world.light_count, 1048576) ||
        (world.terrain && (world.terrain->view_index >= batch.view_count || !world.terrain->stage_mask || (world.terrain->stage_mask & ~63u)))) return false;
    if (world.volume) {
        const auto count = world.volume->water_count;
        if (!ValidArray(world.water_sections, count, std::size(world.volume->water_index))) return false;
        for (const auto index : world.volume->water_index)
            if (index > count) return false;
        if (!ValidVolumeDetail(*world.volume, world.volume_detail, world.water_sections)) return false;
    } else if (world.water_sections || world.volume_detail) {
        return false;
    }
    for (const auto& light : std::span(world.lights, world.light_count)) {
        const auto disk = light.flags & LC_LIGHT_DISK_MASK;
        if (light.flags & LC_LIGHT_ORIENTED) {
            if (!(light.flags & LC_LIGHT_BEAM) || ((light.flags >> 12) & 1023u) == 512u || (light.flags >> 22) == 512u) return false;
        } else if (disk && (light.flags & LC_LIGHT_FLAME)) {
            if (light.flags & (LC_LIGHT_AXIS_MASK & ~LC_LIGHT_DISK_SEED_MASK)) return false;
        } else if (light.flags & LC_LIGHT_AXIS_MASK) {
            return false;
        }
        if (!(light.radius > 0 && light.radius <= 1024) || !(light.intensity >= 0) || !std::isfinite(light.intensity) ||
            !std::isfinite(light.phase) || ((light.flags & LC_LIGHT_BEAM) && (light.flags & LC_LIGHT_FLAME)) ||
            ((light.flags & LC_LIGHT_BLACKBODY) && (light.tint < 1000 || light.tint > 4000)) ||
            disk == LC_LIGHT_DISK_MASK || (disk && (light.flags & LC_LIGHT_BEAM)) ||
            ((disk || (light.flags & LC_LIGHT_BEAM)) && (!(light.phase > 0) || light.phase >= light.radius))) return false;
        for (const float coordinate : light.position)
            if (!std::isfinite(coordinate)) return false;
    }
    if (world.flags & LC_WORLD_HAS_VIEW_MODEL) {
        for (float value : world.view_model_projection)
            if (!std::isfinite(value)) return false;
    }
    for (const auto& item : std::span(world.items, world.item_count)) {
        if (item.origin > LC_WORLD_ORIGIN_CUSTOM ||
            (item.kind == LC_WORLD_DYNAMIC_DRAW ? item.index >= world.draw_count
                                                : item.kind != LC_WORLD_INSTANCE_BATCH || item.index >= world.instance_count)) return false;
    }
    for (const auto& draw : std::span(world.draws, world.draw_count)) {
        if (!draw.pipeline || draw.kind > 4 || !draw.count || !draw.instances ||
            !ValidBindings(draw.bindings)) return false;
    }
    for (const auto& instance : std::span(world.instances, world.instance_count)) {
        if (!instance.pipeline || instance.reserved || instance.domain > LC_WORLD_SHADOW ||
            (instance.oit_stage_mask & ~7u) || !instance.instance_count || !instance.instance_stride || !instance.run_count ||
            instance.upload_offset > batch.instance_upload_bytes ||
            uint64_t(instance.instance_count) * instance.instance_stride > batch.instance_upload_bytes - instance.upload_offset ||
            !ValidArray(instance.runs, instance.run_count, 1048576) || !ValidBindings(instance.bindings)) return false;
    }
    if (world.terrain) {
        for (const auto& stage : world.terrain->stages) {
            if ((!stage.pipeline && (stage.bindings.count || stage.bindings.push_bytes)) || !ValidBindings(stage.bindings)) return false;
        }
    }
    return true;
}

void CopyWorld(std::pmr::memory_resource& arena, lc_world_frame_desc& world) {
    auto* draws = Copy(arena, world.draws, world.draw_count);
    auto* instances = Copy(arena, world.instances, world.instance_count);
    world.draws = draws;
    world.instances = instances;
    world.items = Copy(arena, world.items, world.item_count);
    if (world.view) world.view = Copy(arena, world.view, 1);
    world.lights = Copy(arena, world.lights, world.light_count);
    world.parts = Copy(arena, world.parts, world.part_count);
    if (world.volume) {
        world.volume = Copy(arena, world.volume, 1);
        world.water_sections = Copy(arena, world.water_sections, world.volume->water_count);
        world.volume_detail = Copy(arena, world.volume_detail, world.volume->detail_words);
    }
    if (world.terrain) {
        auto* terrain = Copy(arena, world.terrain, 1);
        world.terrain = terrain;
        for (auto& stage : terrain->stages) {
            CopyBindings(arena, stage.bindings);
        }
    }
    for (auto& draw : std::span(draws, world.draw_count)) {
        CopyBindings(arena, draw.bindings);
    }
    for (auto& instance : std::span(instances, world.instance_count)) {
        CopyBindings(arena, instance.bindings);
        instance.runs = Copy(arena, instance.runs, instance.run_count);
    }
}
}  // namespace

std::pmr::memory_resource& BatchEnvelope::Memory() noexcept {
    return _arena;
}

bool ValidSurfaceState(const lc_surface_state& state) noexcept {
    constexpr uint32_t kAllowedFlags = LC_SURFACE_STATE_VISIBLE | LC_SURFACE_STATE_VSYNC | LC_SURFACE_STATE_ALLOW_TEARING | LC_SURFACE_STATE_RECREATE | LC_SURFACE_STATE_HIDDEN | LC_SURFACE_STATE_DISPLAY_CHANGED | LC_SURFACE_STATE_LOW_LATENCY | LC_SURFACE_STATE_DISABLE_PACING | LC_SURFACE_STATE_REFLEX | LC_SURFACE_STATE_REFLEX_BOOST;
    constexpr uint32_t kLatency = LC_SURFACE_STATE_LOW_LATENCY | LC_SURFACE_STATE_DISABLE_PACING | LC_SURFACE_STATE_REFLEX | LC_SURFACE_STATE_REFLEX_BOOST;
    return (state.back_buffer_count == 0 || state.back_buffer_count == 2 || state.back_buffer_count == 3) &&
           std::popcount(state.flags & kLatency) <= 1 && !(state.flags & ~kAllowedFlags) && !((state.flags & LC_SURFACE_STATE_VISIBLE) && (state.flags & LC_SURFACE_STATE_HIDDEN));
}

bool BatchEnvelope::Freeze(const lc_batch_desc& input) {
    auto desc = input;
    if (!ValidSurfaceState(desc.surface) ||
        desc.struct_size != sizeof(desc) || desc.reserved || desc.view_reserved || desc.query_reserved || desc.world_reserved ||
        (desc.flags & ~(LC_BATCH_MEASURE | LC_BATCH_BORROW_POOLED)) ||
        desc.dirty_ranges || desc.dirty_count || !ValidArray(desc.views, desc.view_count, 65536) ||
        !ValidArray(desc.queries, desc.query_count, UINT32_MAX) ||
        !ValidArray(desc.worlds, desc.world_count, 65536)) {
        return false;
    }
    const bool borrow = (desc.flags & LC_BATCH_BORROW_POOLED) != 0;
    auto freeze = [&](const void*& data, uint64_t size) {
        const auto* bytes = static_cast<const radray::byte*>(data);
        if (!ValidArray(bytes, size, PTRDIFF_MAX)) return false;
        if (!borrow) data = Copy(_arena, bytes, size, 8);
        return true;
    };
    if (!freeze(desc.commands, desc.command_bytes) || !freeze(desc.uploads, desc.upload_bytes) ||
        !freeze(desc.instance_uploads, desc.instance_upload_bytes)) {
        return false;
    }
    desc.flags &= ~LC_BATCH_BORROW_POOLED;
    for (const auto& view : std::span(desc.views, desc.view_count))
        if (!ValidView(view)) return false;
    for (const auto& world : std::span(desc.worlds, desc.world_count))
        if (!ValidWorld(world, desc)) return false;
    if (borrow) {
        Batch = desc;
        return true;
    }
    auto* views = Copy(_arena, desc.views, desc.view_count);
    desc.views = views;
    for (auto& view : std::span(views, desc.view_count)) {
        CopyView(_arena, view);
    }
    auto* worlds = Copy(_arena, desc.worlds, desc.world_count);
    desc.worlds = worlds;
    for (auto& world : std::span(worlds, desc.world_count)) {
        CopyWorld(_arena, world);
    }
    desc.queries = Copy(_arena, desc.queries, desc.query_count);
    Batch = desc;
    return true;
}

void BatchEnvelope::Reset() {
    Resources.Clear();
    Shadows.clear();
    Batch = {};
    _arena.release();
}
}  // namespace luciora
