#include <luciora/session/batch_envelope.h>

#include <bit>

#include <climits>
#include <cmath>
#include <cstring>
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
    constexpr uint32_t kStages = LC_WORLD_CLEAR | LC_WORLD_SKY | LC_WORLD_MAIN;
    if (world.struct_size != sizeof(world) || !(world.flags & kStages) || (world.flags & ~kStages) || world.reserved ||
        !world.color.texture || !world.depth.texture ||
        world.area.x < 0 || world.area.y < 0 || !world.area.width || !world.area.height ||
        !ValidArray(world.draws, world.draw_count, 1048576) || !ValidArray(world.instances, world.instance_count, 1048576) ||
        !ValidArray(world.items, world.item_count, 1048576) ||
        (world.terrain && (world.terrain->view_index >= batch.view_count || !world.terrain->stage_mask || (world.terrain->stage_mask & ~63u)))) return false;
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
    auto& helpers = world.helpers;
    for (auto* helper : {&helpers.blit_depth, &helpers.blit_depth_during_depth_bounds, &helpers.blit_depth_bounds,
                         &helpers.oit_depth_bounds_cull, &helpers.oit_composite, &helpers.integrate_depth}) {
        if ((!helper->pipeline && helper->bindings.count) || !ValidBindings(helper->bindings)) return false;
    }
    return true;
}

void CopyWorld(std::pmr::memory_resource& arena, lc_world_frame_desc& world) {
    auto& helpers = world.helpers;
    for (auto* helper : {&helpers.blit_depth, &helpers.blit_depth_during_depth_bounds, &helpers.blit_depth_bounds,
                         &helpers.oit_depth_bounds_cull, &helpers.oit_composite, &helpers.integrate_depth})
        CopyBindings(arena, helper->bindings);
    auto* draws = Copy(arena, world.draws, world.draw_count);
    auto* instances = Copy(arena, world.instances, world.instance_count);
    world.draws = draws;
    world.instances = instances;
    world.items = Copy(arena, world.items, world.item_count);
    if (world.view) world.view = Copy(arena, world.view, 1);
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
