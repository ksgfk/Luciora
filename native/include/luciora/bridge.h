#pragma once

#include <stdint.h>
#include <luciora/platform.h>

#define LUCIORA_ABI_VERSION 12u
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

LUCIORA_ENUM(luciora_surface_archetype){
    LUCIORA_ARCHETYPE_DEFAULT, LUCIORA_ARCHETYPE_STONE, LUCIORA_ARCHETYPE_METAL, LUCIORA_ARCHETYPE_WOOD,
    LUCIORA_ARCHETYPE_FOLIAGE_LEAVES, LUCIORA_ARCHETYPE_FOLIAGE_CROSS, LUCIORA_ARCHETYPE_WATER, LUCIORA_ARCHETYPE_GLASS,
    LUCIORA_ARCHETYPE_EMISSIVE, LUCIORA_ARCHETYPE_AMETHYST, LUCIORA_ARCHETYPE_CLOTH, LUCIORA_ARCHETYPE_SLIME};
LUCIORA_ENUM(luciora_translucency_family){LUCIORA_TRANSLUCENCY_NONE, LUCIORA_REFRACTIVE_FLUID, LUCIORA_TRANSLUCENT_SURFACE};
LUCIORA_ENUM(luciora_wind_mode){LUCIORA_WIND_NONE, LUCIORA_WIND_LEAVES, LUCIORA_WIND_CROSS_PLANT, LUCIORA_WIND_HANGING};
// Terrain b.z holds material_id in the low half and these flags in the high half. b.w is four UNORM8 AO values.
LUCIORA_ENUM(luciora_face_flags){LUCIORA_FACE_HAS_PBR_NORMAL = 1, LUCIORA_FACE_HAS_PBR_SPECULAR = 2};

typedef struct luciora_material_desc {
    uint32_t struct_size;
    luciora_surface_archetype archetype;
    luciora_translucency_family translucency_family;
    luciora_wind_mode wind_mode;
    // All scalars are finite and in [0, 1] except emission and wind_strength, which are nonnegative.
    float roughness;
    float metallic;
    float reflectance;
    float emission;
    float porosity;
    float subsurface;
    float upward_normal_weight;
    float wind_strength;
    float reactive_weight;  // Positive values exclude stable temporal accumulation.
} luciora_material_desc;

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
    uint32_t rigid_mesh_size;
    uint32_t rigid_instance_size;
    uint32_t particle_instance_size;
    uint32_t material_size;
    uint32_t rigid_vertex_size;
    uint32_t extension_size;
    uint32_t environment_size;
} luciora_abi_info;

LUCIORA_ENUM(luciora_scene_extension_tag){
    LUCIORA_SCENE_EXT_ENVIRONMENT = 1u};

LUCIORA_ENUM(luciora_camera_medium){
    LUCIORA_MEDIUM_AIR = 0u,
    LUCIORA_MEDIUM_WATER = 1u,
    LUCIORA_MEDIUM_LAVA = 2u,
    LUCIORA_MEDIUM_POWDER_SNOW = 3u};

LUCIORA_ENUM(luciora_dimension_flags){
    LUCIORA_DIM_HAS_SKYLIGHT = 1u << 0,
    LUCIORA_DIM_OVERWORLD = 1u << 1,
    LUCIORA_DIM_NETHER = 1u << 2,
    LUCIORA_DIM_END = 1u << 3};

typedef struct luciora_scene_extension_desc {
    uint32_t tag;
    uint32_t flags;
    const void* data;
    uint64_t byte_size;
} luciora_scene_extension_desc;

typedef struct luciora_environment_desc {
    uint32_t struct_size;
    uint32_t dimension_flags;
    float sun_direction[3];   // World-space unit vector, or zero when absent.
    float moon_direction[3];  // World-space unit vector, or zero when absent.
    float sky_base_color[3];
    float celestial_angle;
    int64_t day_time;
    float rain_level;
    float thunder_level;
    luciora_camera_medium camera_medium;
    float unjittered_projection[16];
    float prev_unjittered_projection[16];
    float prev_view_rotation[16];
    float prev_camera_delta[3];  // Previous camera minus current camera in world space.
    float jitter_ndc[2];
    uint32_t has_temporal_history;
    uint32_t reserved;
} luciora_environment_desc;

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

typedef struct luciora_buffer_slice {
    luciora_resource_id resource_id;
    uint64_t byte_offset;
    uint64_t byte_size;
} luciora_buffer_slice;

LUCIORA_ENUM(luciora_frame_flags){LUCIORA_FRAME_VALIDATE = 1};
LUCIORA_ENUM(luciora_capability_flags){
    LUCIORA_CAP_DRAW_PASSTHROUGH = 1u << 0,
    LUCIORA_CAP_SAFE_CANVAS_WRAP = 1u << 1,
    LUCIORA_CAP_JITTER_REDIRECT = 1u << 2,
    LUCIORA_CAP_SHADER_REPLACEABLE = 1u << 3,
    LUCIORA_CAP_VERTEX_POSITION_KNOWN = 1u << 4,
    LUCIORA_CAP_RESIDENT_360_SCENE = 1u << 5,
    LUCIORA_CAP_ATLAS_MATERIAL_LUT = 1u << 6,
    LUCIORA_CAP_COMPANION_NORMAL = 1u << 7,
    LUCIORA_CAP_COMPANION_SPECULAR = 1u << 8,
    LUCIORA_CAP_EXACT_PRIMITIVE_MATERIAL = 1u << 9,
    LUCIORA_CAP_PURE_VOXEL_AO = 1u << 10,
    LUCIORA_CAP_MOTION_HISTORY = 1u << 11};
LUCIORA_ENUM(luciora_takeover_level){LUCIORA_TAKEOVER_L1_PER_DRAW = 1, LUCIORA_TAKEOVER_L2_PREP_ELISION = 2, LUCIORA_TAKEOVER_L3_EXCLUSIVE_RESIDENT = 3};
LUCIORA_ENUM(luciora_terrain_format){LUCIORA_TERRAIN_VANILLA_PACKED = 0u, LUCIORA_TERRAIN_VANILLA_SLIM = 1u, LUCIORA_TERRAIN_TITAN_CLUSTER_SOA = 2u};
LUCIORA_ENUM(luciora_terrain_upload_phase){LUCIORA_TERRAIN_UPLOAD_POST_WORLD = 1, LUCIORA_TERRAIN_UPLOAD_PRE_WORLD = 2};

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
    luciora_terrain_format format;
    uint32_t reserved;
} luciora_terrain_layer_desc;

typedef struct luciora_terrain_section_desc {
    uint32_t struct_size;
    int32_t origin[3];
    int64_t fade_start_ms;
    float min_xyz[3];  // Section-local, including all layers.
    float max_xyz[3];
    uint32_t layer_count;
    uint32_t section_id;                                     // Dense, 1..1048576, scoped to world_epoch.
    luciora_terrain_layer_desc layers[LUCIORA_LAYER_COUNT];  // First layer_count entries are populated.
} luciora_terrain_section_desc;

typedef struct luciora_terrain_scene_desc {
    uint32_t struct_size;
    uint32_t visible_section_count;
    luciora_resource_id block_atlas;
    luciora_resource_id lightmap;
    const uint32_t* visible_section_ids;
    uint64_t visible_section_bytes;
    // Optional RGBA8_UNORM companions share the block atlas layout, including every mip and sprite UV.
    luciora_resource_id normal_atlas;    // Tangent normal XY, direct AO, height.
    luciora_resource_id specular_atlas;  // Roughness, metallic, reflectance, emission.
    uint32_t atlas_width;
    uint32_t atlas_height;
    uint32_t atlas_mip_levels;  // Includes level zero.
    // Apply removals before upserts, then resolve the unique visible IDs. A new epoch starts empty.
    uint32_t upserted_section_count;
    const luciora_terrain_section_desc* upserted_sections;
    uint64_t upserted_section_bytes;
    const uint32_t* removed_section_ids;
    uint64_t removed_section_bytes;
    uint32_t removed_section_count;
    uint32_t reserved;
    luciora_resource_id material_lut_atlas;
    uint32_t material_lut_width;
    uint32_t material_lut_height;
    uint32_t capability_flags;
    luciora_takeover_level takeover_level;
} luciora_terrain_scene_desc;

LUCIORA_ENUM(luciora_alpha_mode){LUCIORA_ALPHA_OPAQUE, LUCIORA_ALPHA_CUTOUT, LUCIORA_ALPHA_TRANSLUCENT};
LUCIORA_ENUM(luciora_vertex_layout){LUCIORA_VERTEX_ENTITY, LUCIORA_VERTEX_NEW_ENTITY, LUCIORA_VERTEX_BLOCK,
                                    LUCIORA_VERTEX_PARTICLE, LUCIORA_VERTEX_POSITION_COLOR_TEX_LIGHT, LUCIORA_VERTEX_ENTITY_GLINT_SPECIAL};
LUCIORA_ENUM(luciora_semantic_flags){LUCIORA_SEMANTIC_CULL = 1, LUCIORA_SEMANTIC_INLINE_GLINT = 2,
                                     LUCIORA_SEMANTIC_DISSOLVING = 4, LUCIORA_SEMANTIC_EMISSIVE_EYES = 8, LUCIORA_SEMANTIC_HAS_BOUNDS = 16};
LUCIORA_ENUM(luciora_binding_kind){LUCIORA_UNIFORM_BUFFER, LUCIORA_TEXEL_BUFFER, LUCIORA_SAMPLED_TEXTURE, LUCIORA_SUBPASS_INPUT};
LUCIORA_ENUM(luciora_blend_mode){LUCIORA_BLEND_NONE, LUCIORA_BLEND_ALPHA, LUCIORA_BLEND_ADDITIVE, LUCIORA_BLEND_OTHER};
LUCIORA_ENUM(luciora_draw_flags){LUCIORA_INDEXED = 1, LUCIORA_INDIRECT = 2, LUCIORA_SCISSOR = 4};

LUCIORA_ENUM(luciora_geometry_kind){LUCIORA_GEOMETRY_VERTEX_SLICE, LUCIORA_GEOMETRY_RIGID_INSTANCES, LUCIORA_GEOMETRY_PARTICLE_INSTANCES};

typedef struct luciora_rigid_vertex_desc {
    float position[3];  // ModelPart local coordinates in blocks, including inflation and mirroring.
    float normal[3];    // Polygon normal after mirroring.
    float uv[2];        // Before sprite expansion.
} luciora_rigid_vertex_desc;

typedef struct luciora_rigid_mesh_desc {
    uint32_t struct_size;
    uint32_t mesh_id;  // Dense, 1..1048576.
    uint32_t quad_count;
    uint32_t reserved;
    float local_min[3];
    float local_max[3];
    const luciora_rigid_vertex_desc* vertices;  // quad_count * 4 in compilation order, borrowed until upsert returns.
    uint64_t vertex_bytes;
} luciora_rigid_mesh_desc;

// Packed array elements. The ABI query specifies their strides.
typedef struct luciora_rigid_instance_desc {
    uint32_t mesh_id;
    uint32_t material_id;
    uint32_t color_argb;
    uint32_t packed_overlay;
    uint32_t packed_light;
    uint32_t has_prev_matrix;
    float world_rel_matrix[16];       // Includes the draw transform.
    float prev_world_rel_matrix[16];  // Previous rendered pose at the current origin, or current pose on reset.
    float aabb_min[3];
    float aabb_max[3];
    float uv_rect[4];  // u0, u1, v0, v1. Direct textures use 0, 1, 0, 1.
} luciora_rigid_instance_desc;

typedef struct luciora_particle_instance_desc {
    float pos_scale[4];      // Camera-relative center and half size.
    float rotation_quat[4];  // x, y, z, w.
    float uv_rect[4];        // u0, u1, v0, v1.
    uint32_t color_argb;
    uint32_t packed_light;
} luciora_particle_instance_desc;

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
    luciora_geometry_kind geometry_kind;
    uint32_t first_instance;  // Dense in sequence order within each instance stream.
    uint32_t instance_count;
    float aabb_min[3];
    float aabb_max[3];
    // Sorted quads retain the original permutation in index_slice. Each packet owns
    // only the source vertices starting here, in the original draw's coordinates.
    uint32_t source_first_vertex;
    uint32_t capability_flags;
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
    uint32_t capability_flags;
} luciora_opaque_draw_desc;

typedef struct luciora_scene_frame_desc {
    uint32_t struct_size;
    uint32_t pre_world_uploads;
    uint64_t frame_index;
    uint64_t world_epoch;
    uint32_t world_extracted;
    luciora_terrain_upload_phase terrain_upload_phase;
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
    const luciora_rigid_instance_desc* rigid_instances;
    const luciora_particle_instance_desc* particle_instances;
    uint64_t rigid_instance_bytes;
    uint64_t particle_instance_bytes;
    uint32_t flags;
    uint32_t reserved;
    const luciora_scene_extension_desc* extensions;
    uint32_t extension_count;
    uint32_t extension_reserved;
} luciora_scene_frame_desc;

typedef struct luciora_scene_stats {
    uint32_t struct_size;
    uint32_t section_count;
    uint64_t frame_index;
    uint64_t world_epoch;
    uint64_t accepted_frames;
    uint64_t validation_errors;  // Cumulative validation failures at query time, including rejected submissions.
    uint64_t face_count;
    uint64_t solid_faces;
    uint64_t culled_faces;         // Back-facing buckets across all layers.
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
    uint64_t rigid_instance_quads;
    uint64_t particle_instance_quads;
    uint64_t fallback_slice_quads;
    uint32_t material_count;
    uint32_t tagged_semantic_draws;  // Nonzero draw material, independent of per-instance tags.
    uint32_t tagged_rigid_instances;
    uint32_t pbr_atlas_flags;  // LUCIORA_FACE_HAS_PBR_* for live companion textures.
    uint32_t resident_sections;
} luciora_scene_stats;

// Initialize the leading size on every descriptor, including outputs. Serialize calls per sink.
// Descriptors and arrays are borrowed only for the duration of submission, never GPU memory.
// Use fresh increasing nonzero IDs. Texture capacity must be zero.
LUCIORA_SCENE_API uint32_t luciora_get_abi_version(void) LUCIORA_NOEXCEPT;
LUCIORA_SCENE_API luciora_status luciora_query_abi(luciora_abi_info* info) LUCIORA_NOEXCEPT;
LUCIORA_SCENE_API luciora_status luciora_create_scene_sink(luciora_scene_sink** out_sink) LUCIORA_NOEXCEPT;
LUCIORA_SCENE_API void luciora_destroy_scene_sink(luciora_scene_sink* sink) LUCIORA_NOEXCEPT;
LUCIORA_SCENE_API luciora_status luciora_register_resource(luciora_scene_sink* sink, luciora_resource_id id, luciora_resource_kind kind, uint64_t capacity) LUCIORA_NOEXCEPT;
LUCIORA_SCENE_API luciora_status luciora_unregister_resource(luciora_scene_sink* sink, luciora_resource_id id) LUCIORA_NOEXCEPT;
// Atomically replace the initial default-only table. Copies 1..65535 entries, with DEFAULT at index zero.
LUCIORA_SCENE_API luciora_status luciora_set_material_table(luciora_scene_sink* sink, const luciora_material_desc* materials, uint32_t count) LUCIORA_NOEXCEPT;
LUCIORA_SCENE_API luciora_status luciora_upsert_rigid_mesh(luciora_scene_sink* sink, const luciora_rigid_mesh_desc* mesh) LUCIORA_NOEXCEPT;
LUCIORA_SCENE_API luciora_status luciora_remove_rigid_mesh(luciora_scene_sink* sink, uint32_t mesh_id) LUCIORA_NOEXCEPT;
LUCIORA_SCENE_API luciora_status luciora_submit_scene_frame(luciora_scene_sink* sink, const luciora_scene_frame_desc* frame) LUCIORA_NOEXCEPT;
LUCIORA_SCENE_API luciora_status luciora_query_scene_stats(const luciora_scene_sink* sink, luciora_scene_stats* stats) LUCIORA_NOEXCEPT;

#ifdef __cplusplus
}
#endif
#undef LUCIORA_ENUM
#undef LUCIORA_NOEXCEPT
