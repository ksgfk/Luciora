#include <raynium/batch_envelope.h>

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
}  // namespace

std::pmr::memory_resource& BatchEnvelope::Memory() noexcept {
    return _arena;
}

bool BatchEnvelope::Freeze(const rn_batch_desc& input) {
    auto desc = input;
    if (desc.struct_size != sizeof(desc) || desc.reserved || desc.view_reserved || desc.capture_reserved || desc.query_reserved ||
        (desc.flags & ~(RN_BATCH_MEASURE | RN_BATCH_BORROW_POOLED)) ||
        !ValidArray(desc.views, desc.view_count, 65536) || !ValidArray(desc.dirty_ranges, desc.dirty_count, UINT32_MAX) ||
        !ValidArray(desc.captures, desc.capture_count, 4096) || !ValidArray(desc.queries, desc.query_count, UINT32_MAX)) {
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
