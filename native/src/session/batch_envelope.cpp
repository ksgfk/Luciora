#include <raynium/session/batch_envelope.h>

#include <climits>
#include <cstring>
#include <span>

namespace raynium {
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

bool FreezeView(std::pmr::memory_resource& arena, rn_terrain_view_desc& view, bool borrow) {
    if (view.struct_size != sizeof(view) ||
        !ValidArray(view.indices, view.index_count, 65536) || !ValidArray(view.meshes, view.mesh_count, 65536) ||
        !ValidArray(view.removed_meshes, view.removed_mesh_count, 1048576) ||
        !ValidArray(view.visible, view.visible_count, 1048576) || !ValidArray(view.instances, view.instance_count, 1048576)) {
        return false;
    }
    const bool pooled = (view.flags & RN_FRAME_INSTANCE_POOL) != 0;
    if (view.instance_reserved || (pooled
                                       ? (view.instance_capacity > 1048576 || !ValidArray(view.instance_slots, view.instance_count, 1048576))
                                       : (view.instance_slots || view.instance_capacity || view.instance_base_version))) {
        return false;
    }
    if (borrow) return true;
    if (pooled) view.instance_slots = Copy(arena, view.instance_slots, view.instance_count);
    auto* meshes = Copy(arena, view.meshes, view.mesh_count);
    view.meshes = meshes;
    for (auto& mesh : std::span(meshes, view.mesh_count)) {
        if (mesh.vertices && mesh.vertex_count && mesh.vertex_count <= 1048576) {
            mesh.vertices = Copy(arena, static_cast<const radray::byte*>(mesh.vertices), size_t(mesh.vertex_count) * 28, 8);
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
        if (update.indices && update.count <= (16u << 20)) {
            update.indices = Copy(arena, update.indices, update.count);
        } else {
            update.indices = nullptr;
        }
    }
    view.removed_meshes = Copy(arena, view.removed_meshes, view.removed_mesh_count);
    const size_t visibleStride = sizeof(rn_visible_item) + ((view.flags & RN_FRAME_TERRAIN_VISIBLE_IDS) ? sizeof(rn_terrain_draw_ids) : 0);
    view.visible = reinterpret_cast<const rn_visible_item*>(Copy(arena, reinterpret_cast<const radray::byte*>(view.visible),
                                                                 visibleStride * view.visible_count, alignof(rn_visible_item)));
    view.instances = Copy(arena, view.instances, view.instance_count);
    return true;
}

bool FreezeBindings(std::pmr::memory_resource& arena, rn_world_bindings& bindings, bool borrow) {
    if (!ValidArray(bindings.entries, bindings.count, 256) ||
        !ValidArray(bindings.push, bindings.push_bytes, 65536) || bindings.push_bytes % 4) return false;
    if (!borrow) {
        bindings.entries = Copy(arena, bindings.entries, bindings.count);
        bindings.push = Copy(arena, bindings.push, bindings.push_bytes, 4);
    }
    return true;
}

bool FreezeInstance(std::pmr::memory_resource& arena, rn_world_instance_batch& instance, bool borrow, uint64_t uploadBytes) {
    if (!instance.pipeline || instance.reserved || instance.domain > RN_WORLD_SHADOW ||
        (instance.oit_stage_mask & ~7u) || !instance.instance_count || !instance.instance_stride || !instance.run_count ||
        instance.upload_offset > uploadBytes ||
        uint64_t(instance.instance_count) * instance.instance_stride > uploadBytes - instance.upload_offset ||
        !ValidArray(instance.runs, instance.run_count, 1048576) || !FreezeBindings(arena, instance.bindings, borrow)) return false;
    if (!borrow) instance.runs = Copy(arena, instance.runs, instance.run_count);
    return true;
}

bool FreezeWorld(std::pmr::memory_resource& arena, rn_world_frame_desc& world, const rn_batch_desc& batch, bool borrow) {
    constexpr uint32_t kAllowedFlags = RN_WORLD_CLEAR | RN_WORLD_SKY | RN_WORLD_MAIN;
    if (world.struct_size != sizeof(world) || !world.flags || (world.flags & ~kAllowedFlags) || world.reserved ||
        !world.color.texture || !world.depth.texture ||
        world.area.x < 0 || world.area.y < 0 || !world.area.width || !world.area.height ||
        !ValidArray(world.draws, world.draw_count, 1048576) || !ValidArray(world.instances, world.instance_count, 1048576) ||
        !ValidArray(world.items, world.item_count, 1048576) ||
        (world.terrain && (world.terrain->view_index >= batch.view_count || !world.terrain->stage_mask || (world.terrain->stage_mask & ~63u)))) return false;
    for (const auto& item : std::span(world.items, world.item_count)) {
        if (item.origin > RN_WORLD_ORIGIN_CUSTOM ||
            (item.kind == RN_WORLD_DYNAMIC_DRAW ? item.index >= world.draw_count
                                                : item.kind != RN_WORLD_INSTANCE_BATCH || item.index >= world.instance_count)) return false;
    }
    for (const auto& draw : std::span(world.draws, world.draw_count)) {
        auto checked = draw.bindings;
        if (!draw.pipeline || draw.kind > 4 || !draw.count || !draw.instances ||
            !FreezeBindings(arena, checked, true)) return false;
    }
    for (auto instance : std::span(world.instances, world.instance_count)) {
        if (!FreezeInstance(arena, instance, true, batch.instance_upload_bytes)) return false;
    }
    if (world.terrain) {
        for (const auto& stage : world.terrain->stages) {
            auto checked = stage.bindings;
            if ((!stage.pipeline && checked.count) || checked.push_bytes || !FreezeBindings(arena, checked, true)) return false;
        }
    }
    auto& helpers = world.helpers;
    for (auto* helper : {&helpers.blit_depth, &helpers.blit_depth_during_depth_bounds, &helpers.blit_depth_bounds,
                         &helpers.oit_depth_bounds_cull, &helpers.oit_composite, &helpers.integrate_depth}) {
        if ((!helper->pipeline && helper->bindings.count) || !FreezeBindings(arena, helper->bindings, borrow)) return false;
    }
    if (borrow) return true;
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
            if (!FreezeBindings(arena, stage.bindings, false)) return false;
        }
    }
    for (auto& draw : std::span(draws, world.draw_count)) {
        if (!FreezeBindings(arena, draw.bindings, false)) return false;
    }
    for (auto& instance : std::span(instances, world.instance_count)) {
        if (!FreezeInstance(arena, instance, false, batch.instance_upload_bytes)) return false;
    }
    return true;
}
}  // namespace

std::pmr::memory_resource& BatchEnvelope::Memory() noexcept {
    return _arena;
}

bool BatchEnvelope::Freeze(const rn_batch_desc& input) {
    auto desc = input;
    if (desc.struct_size != sizeof(desc) || desc.reserved || desc.view_reserved || desc.capture_reserved || desc.query_reserved || desc.world_reserved ||
        (desc.flags & ~(RN_BATCH_MEASURE | RN_BATCH_BORROW_POOLED | RN_BATCH_SKIP_PRESENT)) ||
        !ValidArray(desc.views, desc.view_count, 65536) || !ValidArray(desc.dirty_ranges, desc.dirty_count, UINT32_MAX) ||
        !ValidArray(desc.captures, desc.capture_count, 4096) || !ValidArray(desc.queries, desc.query_count, UINT32_MAX) ||
        !ValidArray(desc.worlds, desc.world_count, 65536)) {
        return false;
    }
    const bool borrow = (desc.flags & RN_BATCH_BORROW_POOLED) != 0;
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
    auto* views = Copy(_arena, desc.views, desc.view_count);
    desc.views = views;
    for (auto& view : std::span(views, desc.view_count)) {
        if (!FreezeView(_arena, view, borrow)) return false;
    }
    auto* worlds = Copy(_arena, desc.worlds, desc.world_count);
    desc.worlds = worlds;
    for (auto& world : std::span(worlds, desc.world_count)) {
        if (!FreezeWorld(_arena, world, desc, borrow)) return false;
    }
    desc.dirty_ranges = Copy(_arena, desc.dirty_ranges, desc.dirty_count);
    desc.flags &= ~RN_BATCH_BORROW_POOLED;
    desc.captures = Copy(_arena, desc.captures, desc.capture_count);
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
}  // namespace raynium
