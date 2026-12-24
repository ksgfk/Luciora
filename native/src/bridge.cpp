#include <luciora/bridge.h>
#include <luciora/scene/scene_sink.h>

#include <cstddef>
#include <cstdio>

static_assert(sizeof(luciora_abi_info) == 76 && offsetof(luciora_abi_info, rigid_vertex_size) == 64 &&
              offsetof(luciora_abi_info, extension_size) == 68 && offsetof(luciora_abi_info, environment_size) == 72 &&
              sizeof(luciora_quad_range) == 8);
static_assert(sizeof(luciora_scene_extension_desc) == 24 && offsetof(luciora_scene_extension_desc, data) == 8 &&
              offsetof(luciora_scene_extension_desc, byte_size) == 16);
static_assert(sizeof(luciora_environment_desc) == 288 && offsetof(luciora_environment_desc, day_time) == 48 &&
              offsetof(luciora_environment_desc, unjittered_projection) == 68 &&
              offsetof(luciora_environment_desc, prev_camera_delta) == 260 &&
              offsetof(luciora_environment_desc, has_temporal_history) == 280);
static_assert(sizeof(luciora_material_desc) == 52 && offsetof(luciora_material_desc, roughness) == 16 &&
              offsetof(luciora_material_desc, reactive_weight) == 48);
static_assert(offsetof(luciora_scene_stats, material_count) == 144 && offsetof(luciora_scene_stats, tagged_rigid_instances) == 152);
static_assert(sizeof(luciora_rigid_vertex_desc) == 32 && offsetof(luciora_rigid_vertex_desc, normal) == 12 && offsetof(luciora_rigid_vertex_desc, uv) == 24);
static_assert(sizeof(luciora_rigid_mesh_desc) == 56 && offsetof(luciora_rigid_mesh_desc, local_min) == 16 &&
              offsetof(luciora_rigid_mesh_desc, vertices) == 40 && offsetof(luciora_rigid_mesh_desc, vertex_bytes) == 48);
static_assert(sizeof(luciora_rigid_instance_desc) == 192 && offsetof(luciora_rigid_instance_desc, world_rel_matrix) == 24 &&
              offsetof(luciora_rigid_instance_desc, prev_world_rel_matrix) == 88 && offsetof(luciora_rigid_instance_desc, aabb_min) == 152 &&
              offsetof(luciora_rigid_instance_desc, uv_rect) == 176);
static_assert(sizeof(luciora_particle_instance_desc) == 56 && offsetof(luciora_particle_instance_desc, color_argb) == 48);
static_assert(offsetof(luciora_semantic_draw_desc, geometry_kind) == 288 && offsetof(luciora_semantic_draw_desc, aabb_min) == 300);
static_assert(offsetof(luciora_scene_frame_desc, rigid_instances) == 432 && offsetof(luciora_scene_frame_desc, particle_instance_bytes) == 456);
static_assert(offsetof(luciora_scene_stats, rigid_instance_quads) == 120);
static_assert(sizeof(luciora_world_view_desc) == 260 && offsetof(luciora_world_view_desc, camera_block) == 196);
static_assert(sizeof(luciora_scene_frame_desc) == 488 && offsetof(luciora_scene_frame_desc, view) == 32 && offsetof(luciora_scene_frame_desc, terrain) == 304 &&
              offsetof(luciora_scene_frame_desc, extensions) == 472 && offsetof(luciora_scene_frame_desc, extension_count) == 480 &&
              offsetof(luciora_scene_frame_desc, extension_reserved) == 484);
static_assert(sizeof(luciora_terrain_scene_desc) == 136 && offsetof(luciora_terrain_scene_desc, visible_section_ids) == 24);
static_assert(offsetof(luciora_terrain_scene_desc, normal_atlas) == 40 && offsetof(luciora_terrain_scene_desc, specular_atlas) == 48);
static_assert(offsetof(luciora_terrain_scene_desc, atlas_width) == 56 && offsetof(luciora_terrain_scene_desc, atlas_height) == 60);
static_assert(offsetof(luciora_terrain_scene_desc, atlas_mip_levels) == 64 && offsetof(luciora_terrain_scene_desc, reserved) == 108);
static_assert(offsetof(luciora_scene_stats, pbr_atlas_flags) == 156);
static_assert(sizeof(luciora_terrain_section_desc) == 464 && offsetof(luciora_terrain_section_desc, layers) == 56);
static_assert(sizeof(luciora_terrain_layer_desc) == 136 && offsetof(luciora_terrain_layer_desc, buckets) == 72);
static_assert(offsetof(luciora_scene_frame_desc, terrain_upload_phase) == 28);
static_assert(alignof(luciora_terrain_scene_desc) == 8);
static_assert(offsetof(luciora_terrain_scene_desc, visible_section_count) == 4);
static_assert(offsetof(luciora_terrain_scene_desc, block_atlas) == 8);
static_assert(offsetof(luciora_terrain_scene_desc, lightmap) == 16);
static_assert(offsetof(luciora_terrain_scene_desc, visible_section_bytes) == 32);
static_assert(offsetof(luciora_terrain_scene_desc, upserted_section_count) == 68);
static_assert(offsetof(luciora_terrain_scene_desc, upserted_sections) == 72);
static_assert(offsetof(luciora_terrain_scene_desc, upserted_section_bytes) == 80);
static_assert(offsetof(luciora_terrain_scene_desc, removed_section_ids) == 88);
static_assert(offsetof(luciora_terrain_scene_desc, removed_section_bytes) == 96);
static_assert(offsetof(luciora_terrain_scene_desc, removed_section_count) == 104);
static_assert(alignof(luciora_scene_frame_desc) == 8);
static_assert(offsetof(luciora_scene_frame_desc, flags) == 464);
static_assert(offsetof(luciora_scene_frame_desc, reserved) == 468);
static_assert(alignof(luciora_terrain_layer_desc) == 8);
static_assert(alignof(luciora_terrain_section_desc) == 8);
static_assert(offsetof(luciora_terrain_section_desc, section_id) == 52);
static_assert(alignof(luciora_scene_stats) == 8);
static_assert(offsetof(luciora_scene_stats, resident_sections) == 160);
static_assert(offsetof(luciora_terrain_scene_desc, material_lut_atlas) == 112 && offsetof(luciora_terrain_scene_desc, takeover_level) == 132);
static_assert(offsetof(luciora_semantic_draw_desc, capability_flags) == 328 && offsetof(luciora_opaque_draw_desc, capability_flags) == 388);
static_assert(sizeof(luciora_buffer_slice) == 24 && offsetof(luciora_buffer_slice, byte_size) == 16);
static_assert(sizeof(luciora_semantic_draw_desc) == 336 && offsetof(luciora_semantic_draw_desc, vertex_slice) == 32 &&
              offsetof(luciora_semantic_draw_desc, world_rel_matrix) == 136 && offsetof(luciora_semantic_draw_desc, glint_alpha) == 280);
static_assert(sizeof(luciora_opaque_binding_desc) == 48 && offsetof(luciora_opaque_binding_desc, resource) == 16);
static_assert(sizeof(luciora_opaque_draw_desc) == 392 && offsetof(luciora_opaque_draw_desc, vertex_slices) == 112 &&
              offsetof(luciora_opaque_draw_desc, bindings) == 352 && offsetof(luciora_opaque_draw_desc, push_constants) == 376);
static_assert(offsetof(luciora_scene_frame_desc, view_model_projection) == 312 && offsetof(luciora_scene_frame_desc, semantic_draws) == 376 &&
              offsetof(luciora_scene_frame_desc, world_projection) == 408);
static_assert(offsetof(luciora_scene_stats, domain_draws) == 80);
static_assert(sizeof(luciora_scene_stats) == 168 && offsetof(luciora_scene_stats, heap_count) == 64);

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
             sizeof(luciora_buffer_slice), sizeof(luciora_semantic_draw_desc), sizeof(luciora_opaque_draw_desc), sizeof(luciora_opaque_binding_desc),
             sizeof(luciora_rigid_mesh_desc), sizeof(luciora_rigid_instance_desc), sizeof(luciora_particle_instance_desc), sizeof(luciora_material_desc),
             sizeof(luciora_rigid_vertex_desc), sizeof(luciora_scene_extension_desc), sizeof(luciora_environment_desc)};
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

luciora_status luciora_set_material_table(luciora_scene_sink* sink, const luciora_material_desc* materials, uint32_t count) noexcept {
    if (!sink) return Fail("Missing scene sink");
    try {
        return sink->Scene.SetMaterialTable(materials, count);
    } catch (...) {
        return Fail("Material table allocation failed");
    }
}

luciora_status luciora_upsert_rigid_mesh(luciora_scene_sink* sink, const luciora_rigid_mesh_desc* mesh) noexcept {
    if (!sink) return Fail("Missing scene sink");
    try {
        return sink->Scene.UpsertRigidMesh(mesh);
    } catch (...) {
        return Fail("Rigid mesh registration failed");
    }
}

luciora_status luciora_remove_rigid_mesh(luciora_scene_sink* sink, uint32_t mesh_id) noexcept {
    return sink ? sink->Scene.RemoveRigidMesh(mesh_id) : Fail("Missing scene sink");
}

luciora_status luciora_submit_scene_frame(luciora_scene_sink* sink, const luciora_scene_frame_desc* frame) noexcept {
    return sink ? sink->Scene.Submit(frame) : Fail("Missing scene sink");
}

luciora_status luciora_query_scene_stats(const luciora_scene_sink* sink, luciora_scene_stats* stats) noexcept {
    return sink ? sink->Scene.Query(stats) : Fail("Missing scene sink");
}

}  // extern "C"
