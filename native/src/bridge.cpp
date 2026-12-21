#include <luciora/bridge.h>
#include <luciora/scene/scene_sink.h>

#include <cstddef>
#include <cstdio>

static_assert(sizeof(luciora_abi_info) == 48 && sizeof(luciora_quad_range) == 8);
static_assert(sizeof(luciora_world_view_desc) == 260 && offsetof(luciora_world_view_desc, camera_block) == 196);
static_assert(sizeof(luciora_scene_frame_desc) == 432 && offsetof(luciora_scene_frame_desc, view) == 32 && offsetof(luciora_scene_frame_desc, terrain) == 304);
static_assert(sizeof(luciora_terrain_scene_desc) == 40 && offsetof(luciora_terrain_scene_desc, sections) == 24);
static_assert(sizeof(luciora_terrain_section_desc) == 440 && offsetof(luciora_terrain_section_desc, layers) == 56);
static_assert(sizeof(luciora_terrain_layer_desc) == 128 && offsetof(luciora_terrain_layer_desc, buckets) == 72);
static_assert(sizeof(luciora_buffer_slice) == 24 && offsetof(luciora_buffer_slice, byte_size) == 16);
static_assert(sizeof(luciora_semantic_draw_desc) == 288 && offsetof(luciora_semantic_draw_desc, vertex_slice) == 32 &&
              offsetof(luciora_semantic_draw_desc, world_rel_matrix) == 136 && offsetof(luciora_semantic_draw_desc, glint_alpha) == 280);
static_assert(sizeof(luciora_opaque_binding_desc) == 48 && offsetof(luciora_opaque_binding_desc, resource) == 16);
static_assert(sizeof(luciora_opaque_draw_desc) == 392 && offsetof(luciora_opaque_draw_desc, vertex_slices) == 112 &&
              offsetof(luciora_opaque_draw_desc, bindings) == 352 && offsetof(luciora_opaque_draw_desc, push_constants) == 376);
static_assert(offsetof(luciora_scene_frame_desc, view_model_projection) == 312 && offsetof(luciora_scene_frame_desc, semantic_draws) == 376 &&
              offsetof(luciora_scene_frame_desc, world_projection) == 408);
static_assert(offsetof(luciora_scene_stats, domain_draws) == 80);
static_assert(sizeof(luciora_scene_stats) == 120 && offsetof(luciora_scene_stats, heap_count) == 64);

namespace {
luciora_status Fail(const char* message) noexcept {
    std::fprintf(stderr, "[Luciora] %s\n", message);
    return LUCIORA_STATUS_FAILED;
}
}  // namespace

extern "C" {

uint32_t luciora_get_abi_version() noexcept {
    return LUCIORA_ABI_VERSION;
}

luciora_status luciora_query_abi(luciora_abi_info* info) noexcept {
    if (!info || info->abi_info_size != sizeof(*info)) return Fail("Invalid ABI info");
    *info = {sizeof(*info), LUCIORA_ABI_VERSION, sizeof(luciora_scene_frame_desc), sizeof(luciora_world_view_desc),
             sizeof(luciora_terrain_scene_desc), sizeof(luciora_terrain_section_desc), sizeof(luciora_terrain_layer_desc), sizeof(luciora_scene_stats),
             sizeof(luciora_buffer_slice), sizeof(luciora_semantic_draw_desc), sizeof(luciora_opaque_draw_desc), sizeof(luciora_opaque_binding_desc)};
    return LUCIORA_STATUS_OK;
}

luciora_status luciora_create_scene_sink(luciora_scene_sink** out) noexcept {
    if (!out) return Fail("Missing scene sink output");
    *out = nullptr;
    try {
        *out = new luciora_scene_sink{};
        return LUCIORA_STATUS_OK;
    } catch (...) {
        return Fail("Scene sink allocation failed");
    }
}

void luciora_destroy_scene_sink(luciora_scene_sink* sink) noexcept {
    delete sink;
}

luciora_status luciora_register_resource(luciora_scene_sink* sink, luciora_resource_id id, luciora_resource_kind kind, uint64_t capacity) noexcept {
    if (!sink) return Fail("Missing scene sink");
    try {
        return sink->Scene.Register(id, kind, capacity);
    } catch (...) {
        return Fail("Resource registry allocation failed");
    }
}

luciora_status luciora_unregister_resource(luciora_scene_sink* sink, luciora_resource_id id) noexcept {
    return sink ? sink->Scene.Unregister(id) : Fail("Missing scene sink");
}

luciora_status luciora_submit_scene_frame(luciora_scene_sink* sink, const luciora_scene_frame_desc* frame) noexcept {
    return sink ? sink->Scene.Submit(frame) : Fail("Missing scene sink");
}

luciora_status luciora_query_scene_stats(const luciora_scene_sink* sink, luciora_scene_stats* stats) noexcept {
    return sink ? sink->Scene.Query(stats) : Fail("Missing scene sink");
}

}  // extern "C"
