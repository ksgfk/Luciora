#pragma once

#include <stdint.h>
#include <luciora/platform.h>

#define LUCIORA_ABI_VERSION 3u
#define LUCIORA_BUCKET_COUNT 7u
#define LUCIORA_LAYER_COUNT 3u

#ifdef __cplusplus
#define LUCIORA_NOEXCEPT noexcept
#define LUCIORA_ENUM(name) enum name : uint32_t
extern "C" {
#else
#define LUCIORA_NOEXCEPT
#define LUCIORA_ENUM(name) \
    typedef uint32_t name; \
    enum name
#endif

LUCIORA_ENUM(luciora_status){LUCIORA_STATUS_OK, LUCIORA_STATUS_FAILED};
LUCIORA_ENUM(luciora_resource_kind){LUCIORA_RESOURCE_BUFFER = 1, LUCIORA_RESOURCE_TEXTURE = 2};
LUCIORA_ENUM(luciora_render_domain){LUCIORA_WORLD_LIT, LUCIORA_WORLD_VFX, LUCIORA_WORLD_UI, LUCIORA_VIEW_MODEL, LUCIORA_SCREEN_GUI};
LUCIORA_ENUM(luciora_temporal_policy){LUCIORA_STABLE, LUCIORA_REACTIVE, LUCIORA_POST_TEMPORAL};
LUCIORA_ENUM(luciora_terrain_layer){LUCIORA_SOLID, LUCIORA_CUTOUT, LUCIORA_TRANSLUCENT};

typedef uint64_t luciora_resource_id;  // Zero denotes an absent resource.
typedef struct luciora_scene_sink luciora_scene_sink;

typedef struct luciora_abi_info {
    uint32_t abi_info_size;
    uint32_t abi_version;
    uint32_t frame_size;
    uint32_t view_size;
    uint32_t terrain_size;
    uint32_t section_size;
    uint32_t layer_size;
    uint32_t stats_size;
    uint32_t slice_size;
    uint32_t semantic_size;
    uint32_t opaque_size;
    uint32_t binding_size;
} luciora_abi_info;

typedef struct luciora_world_view_desc {
    uint32_t struct_size;
    float projection[16];  // All matrices are column-major.
    float view_rotation[16];
    float inv_view_rotation[16];
    int32_t camera_block[3];
    float camera_fraction[3];  // Nonnegative displacement from floor(camera).
    float fog_color[4];
    float fog_distances[4];  // Environmental start/end, render distance start/end.
    float partial_tick;
    uint32_t use_improved_transparency;
} luciora_world_view_desc;

typedef struct luciora_quad_range {
    uint32_t start_quad;
    uint32_t quad_count;
} luciora_quad_range;

typedef struct luciora_terrain_layer_desc {
    uint32_t struct_size;
    luciora_terrain_layer layer;
    luciora_resource_id heap_resource_id;
    uint64_t byte_offset;
    uint64_t byte_size;
    luciora_resource_id index_resource_id;  // Zero for implicit sequential indices.
    uint64_t index_byte_offset;
    uint64_t index_byte_size;
    uint32_t face_count;
    uint32_t index_count;
    uint32_t face_texel_offset;
    uint32_t baked_texel_offset;
    luciora_quad_range buckets[LUCIORA_BUCKET_COUNT];  // +X -X +Y -Y +Z -Z Other. Unsorted layers use Other.
} luciora_terrain_layer_desc;

typedef struct luciora_terrain_section_desc {
    uint32_t struct_size;
    int32_t origin[3];
    int64_t fade_start_ms;
    float min_xyz[3];  // Section-local, including all layers.
    float max_xyz[3];
    uint32_t layer_count;
    uint32_t reserved;
    luciora_terrain_layer_desc layers[LUCIORA_LAYER_COUNT];  // First layer_count entries are populated.
} luciora_terrain_section_desc;

typedef struct luciora_terrain_scene_desc {
    uint32_t struct_size;
    uint32_t section_count;
    luciora_resource_id block_atlas;
    luciora_resource_id lightmap;
    const luciora_terrain_section_desc* sections;
    uint64_t section_bytes;
} luciora_terrain_scene_desc;

LUCIORA_ENUM(luciora_alpha_mode){LUCIORA_ALPHA_OPAQUE, LUCIORA_ALPHA_CUTOUT, LUCIORA_ALPHA_TRANSLUCENT};
LUCIORA_ENUM(luciora_vertex_layout){LUCIORA_VERTEX_ENTITY, LUCIORA_VERTEX_NEW_ENTITY, LUCIORA_VERTEX_BLOCK,
                                    LUCIORA_VERTEX_PARTICLE, LUCIORA_VERTEX_POSITION_COLOR_TEX_LIGHT, LUCIORA_VERTEX_ENTITY_GLINT_SPECIAL};
LUCIORA_ENUM(luciora_semantic_flags){LUCIORA_SEMANTIC_CULL = 1, LUCIORA_SEMANTIC_INLINE_GLINT = 2,
                                     LUCIORA_SEMANTIC_DISSOLVING = 4, LUCIORA_SEMANTIC_EMISSIVE_EYES = 8};
LUCIORA_ENUM(luciora_binding_kind){LUCIORA_UNIFORM_BUFFER, LUCIORA_TEXEL_BUFFER, LUCIORA_SAMPLED_TEXTURE, LUCIORA_SUBPASS_INPUT};
LUCIORA_ENUM(luciora_blend_mode){LUCIORA_BLEND_NONE, LUCIORA_BLEND_ALPHA, LUCIORA_BLEND_ADDITIVE, LUCIORA_BLEND_OTHER};
LUCIORA_ENUM(luciora_draw_flags){LUCIORA_INDEXED = 1, LUCIORA_INDIRECT = 2, LUCIORA_SCISSOR = 4};

typedef struct luciora_buffer_slice {
    luciora_resource_id resource_id;
    uint64_t byte_offset;
    uint64_t byte_size;
} luciora_buffer_slice;

typedef struct luciora_semantic_draw_desc {
    uint32_t struct_size;
    luciora_render_domain domain;
    luciora_temporal_policy temporal_policy;
    luciora_vertex_layout vertex_layout;
    luciora_alpha_mode alpha_mode;
    float alpha_cutoff;
    uint32_t flags;
    uint32_t material_id;
    luciora_buffer_slice vertex_slice;
    luciora_buffer_slice index_slice;  // All zero for sequential quads.
    uint32_t vertex_stride;
    uint32_t index_stride;
    uint32_t vertex_count;
    uint32_t index_count;
    uint32_t first_index;
    int32_t base_vertex;
    luciora_resource_id albedo_texture;
    luciora_resource_id overlay_texture;
    luciora_resource_id lightmap_texture;
    luciora_resource_id aux_texture;
    float world_rel_matrix[16];  // View-model draws retain their own camera space.
    float color_modulator[4];
    float glint_texture_matrix[16];
    float glint_alpha;
    uint32_t sequence;  // Zero-based order across both tracks.
} luciora_semantic_draw_desc;

typedef struct luciora_opaque_binding_desc {
    uint32_t struct_size;
    luciora_binding_kind kind;
    uint32_t slot;                  // Logical uniform index in the compiled pipeline.
    uint32_t binding;               // Physical binding declared by the shader.
    luciora_buffer_slice resource;  // Texture IDs have zero offset and length.
    uint64_t sampler_id;
} luciora_opaque_binding_desc;

#define LUCIORA_VERTEX_SLOTS 8u
typedef struct luciora_opaque_draw_desc {
    uint32_t struct_size;
    luciora_render_domain domain;
    luciora_temporal_policy temporal_policy;
    uint32_t depth_test;
    uint32_t depth_write;
    uint32_t depth_compare;  // RenderPearl CompareOp ordinal (EQUAL = 3).
    uint32_t has_depth_bias;
    luciora_blend_mode blend_mode;
    uint32_t flags;
    uint32_t oit_stage;    // 0 outside OIT, 1 depth bounds, 2 transmittance, 3 accumulate.
    uint64_t pipeline_id;  // Process-local identity, like sampler_id.
    uint32_t index_stride;
    uint32_t element_count;
    uint32_t instance_count;
    uint32_t first_element;
    int32_t base_vertex;
    uint32_t first_instance;
    uint32_t draw_count;
    uint32_t sequence;
    int32_t viewport[4];  // x, y, width, height.
    int32_t scissor[4];
    luciora_buffer_slice vertex_slices[LUCIORA_VERTEX_SLOTS];
    luciora_buffer_slice index_slice;
    luciora_buffer_slice indirect_slice;
    const luciora_opaque_binding_desc* bindings;
    uint32_t binding_count;
    uint32_t world_projection_slot_mask;  // Bit i names logical UBO slot i.
    uint64_t binding_bytes;
    const uint8_t* push_constants;
    uint32_t push_constant_bytes;
    uint32_t reserved;
} luciora_opaque_draw_desc;

typedef struct luciora_scene_frame_desc {
    uint32_t struct_size;
    uint32_t pre_world_uploads;
    uint64_t frame_index;
    uint64_t world_epoch;
    uint32_t world_extracted;
    uint32_t post_world_terrain_upload_after_world;
    luciora_world_view_desc view;
    uint32_t semantic_draw_count;
    uint32_t opaque_draw_count;
    uint32_t has_view_model;
    const luciora_terrain_scene_desc* terrain;
    float view_model_projection[16];
    const luciora_semantic_draw_desc* semantic_draws;
    const luciora_opaque_draw_desc* opaque_draws;
    uint64_t semantic_bytes;
    uint64_t opaque_bytes;
    luciora_buffer_slice world_projection;
} luciora_scene_frame_desc;

typedef struct luciora_scene_stats {
    uint32_t struct_size;
    uint32_t section_count;
    uint64_t frame_index;
    uint64_t world_epoch;
    uint64_t accepted_frames;
    uint64_t validation_errors;
    uint64_t face_count;
    uint64_t solid_faces;
    uint64_t culled_faces;
    uint32_t heap_count;           // Unique physical vertex and index buffers referenced this frame.
    uint32_t visible_bucket_mask;  // Union of the per-section masks for solid layers.
    uint32_t compact_sections;     // At least one extent below 16 blocks.
    uint32_t translucent_sections;
    uint32_t domain_draws[5];
    uint32_t semantic_draws;
    uint32_t opaque_draws;
    uint32_t world_projection_matches;  // Count matched UBO slots, including aliases.
    uint32_t inline_glint_draws;
    uint32_t oit_draws;
} luciora_scene_stats;

// Initialize the leading size on every descriptor, including outputs. Serialize calls per sink.
// Descriptors and arrays are borrowed only for the duration of submission, never GPU memory.
// Use fresh increasing nonzero IDs. Texture capacity must be zero.
LUCIORA_API uint32_t luciora_get_abi_version(void) LUCIORA_NOEXCEPT;
LUCIORA_API luciora_status luciora_query_abi(luciora_abi_info* info) LUCIORA_NOEXCEPT;
LUCIORA_API luciora_status luciora_create_scene_sink(luciora_scene_sink** out_sink) LUCIORA_NOEXCEPT;
LUCIORA_API void luciora_destroy_scene_sink(luciora_scene_sink* sink) LUCIORA_NOEXCEPT;
LUCIORA_API luciora_status luciora_register_resource(luciora_scene_sink* sink, luciora_resource_id id, luciora_resource_kind kind, uint64_t capacity) LUCIORA_NOEXCEPT;
LUCIORA_API luciora_status luciora_unregister_resource(luciora_scene_sink* sink, luciora_resource_id id) LUCIORA_NOEXCEPT;
LUCIORA_API luciora_status luciora_submit_scene_frame(luciora_scene_sink* sink, const luciora_scene_frame_desc* frame) LUCIORA_NOEXCEPT;
LUCIORA_API luciora_status luciora_query_scene_stats(const luciora_scene_sink* sink, luciora_scene_stats* stats) LUCIORA_NOEXCEPT;

#ifdef __cplusplus
}
#endif
#undef LUCIORA_ENUM
#undef LUCIORA_NOEXCEPT
