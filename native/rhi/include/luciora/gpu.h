#pragma once

#include <stdint.h>
#include <stddef.h>
#include <luciora/platform.h>
#include <luciora/bridge.h>

#define LUCIORA_GPU_ABI_VERSION 73u

// Every enum occupies the same 32-bit slot in C, C++ and FFM.
#ifdef __cplusplus
#define LUCIORA_GPU_ENUM(name) enum name : uint32_t
#define LUCIORA_GPU_NOEXCEPT noexcept
#else
#define LUCIORA_GPU_ENUM(name) \
    typedef uint32_t name;     \
    enum name##_values
#define LUCIORA_GPU_NOEXCEPT
#endif
LUCIORA_GPU_ENUM(luciora_gpu_backend){
    LUCIORA_GPU_BACKEND_D3D12 = 1,
    LUCIORA_GPU_BACKEND_VULKAN = 2};

LUCIORA_GPU_ENUM(luciora_gpu_env_flags){
    LUCIORA_GPU_ENV_VALIDATION = 1u,
    LUCIORA_GPU_ENV_SINGLE_THREAD = 2u};

LUCIORA_GPU_ENUM(luciora_gpu_device_features){
    LUCIORA_GPU_DEVICE_WIREFRAME = 1u,
    LUCIORA_GPU_DEVICE_INDIRECT_DRAW = 2u,
    LUCIORA_GPU_DEVICE_INDIRECT_FIRST_INSTANCE = 4u,
    LUCIORA_GPU_DEVICE_TIMESTAMP_QUERIES = 8u,
    LUCIORA_GPU_DEVICE_PERSISTENT_MAPPING = 16u,
    LUCIORA_GPU_DEVICE_NARROW_QUADRILATERAL_LINES = 32u,
    LUCIORA_GPU_DEVICE_LOW_LATENCY = 64u};

// Zero selects auto. Forced direct and indirect are mutually exclusive.
LUCIORA_GPU_ENUM(luciora_gpu_renderer_flags){
    LUCIORA_GPU_RENDERER_DIRECT = 1,
    LUCIORA_GPU_RENDERER_INDIRECT = 2};

LUCIORA_GPU_ENUM(luciora_gpu_pixel_format){
    LUCIORA_GPU_PIXEL_RGBA8 = 0,
    LUCIORA_GPU_PIXEL_R8 = 1,
    LUCIORA_GPU_PIXEL_RGBA16F = 2,
    LUCIORA_GPU_PIXEL_RGBA32F = 3,
    LUCIORA_GPU_PIXEL_DEPTH32F = 4,
    LUCIORA_GPU_PIXEL_R8_SNORM = 5,
    LUCIORA_GPU_PIXEL_RG8_UNORM = 6,
    LUCIORA_GPU_PIXEL_RG8_SNORM = 7,
    LUCIORA_GPU_PIXEL_RGBA8_SNORM = 8,
    LUCIORA_GPU_PIXEL_R16_UNORM = 9,
    LUCIORA_GPU_PIXEL_R16_SNORM = 10,
    LUCIORA_GPU_PIXEL_RG16_UNORM = 11,
    LUCIORA_GPU_PIXEL_RG16_SNORM = 12,
    LUCIORA_GPU_PIXEL_RGBA16_UNORM = 13,
    LUCIORA_GPU_PIXEL_RGBA16_SNORM = 14,
    LUCIORA_GPU_PIXEL_R8_UINT = 15,
    LUCIORA_GPU_PIXEL_R8_SINT = 16,
    LUCIORA_GPU_PIXEL_RG8_UINT = 17,
    LUCIORA_GPU_PIXEL_RG8_SINT = 18,
    LUCIORA_GPU_PIXEL_RGBA8_UINT = 19,
    LUCIORA_GPU_PIXEL_RGBA8_SINT = 20,
    LUCIORA_GPU_PIXEL_R16_UINT = 21,
    LUCIORA_GPU_PIXEL_R16_SINT = 22,
    LUCIORA_GPU_PIXEL_RG16_UINT = 23,
    LUCIORA_GPU_PIXEL_RG16_SINT = 24,
    LUCIORA_GPU_PIXEL_RGBA16_UINT = 25,
    LUCIORA_GPU_PIXEL_RGBA16_SINT = 26,
    LUCIORA_GPU_PIXEL_R32_UINT = 27,
    LUCIORA_GPU_PIXEL_R32_SINT = 28,
    LUCIORA_GPU_PIXEL_RG32_UINT = 29,
    LUCIORA_GPU_PIXEL_RG32_SINT = 30,
    LUCIORA_GPU_PIXEL_RGBA32_UINT = 31,
    LUCIORA_GPU_PIXEL_RGBA32_SINT = 32,
    LUCIORA_GPU_PIXEL_R16_FLOAT = 33,
    LUCIORA_GPU_PIXEL_RG16_FLOAT = 34,
    LUCIORA_GPU_PIXEL_R32_FLOAT = 35,
    LUCIORA_GPU_PIXEL_RG32_FLOAT = 36,
    LUCIORA_GPU_PIXEL_RGB10A2_UNORM = 37,
    LUCIORA_GPU_PIXEL_RGB10A2_UINT = 38,
    LUCIORA_GPU_PIXEL_RG11B10_FLOAT = 39,
    LUCIORA_GPU_PIXEL_D32_FLOAT_S8_UINT = 40,
    LUCIORA_GPU_PIXEL_D24_UNORM_S8_UINT = 41,
    LUCIORA_GPU_PIXEL_D16_UNORM = 42};

LUCIORA_GPU_ENUM(luciora_gpu_texture_flags){
    LUCIORA_GPU_TEXTURE_CUBE = 1,
    LUCIORA_GPU_TEXTURE_ATTACHMENT = 2,
    LUCIORA_GPU_TEXTURE_READBACK = 4};

LUCIORA_GPU_ENUM(luciora_gpu_buffer_usage){
    LUCIORA_GPU_BUFFER_MAP_READ = 1,
    LUCIORA_GPU_BUFFER_MAP_WRITE = 2,
    LUCIORA_GPU_BUFFER_CLIENT_STORAGE = 4,
    LUCIORA_GPU_BUFFER_COPY_DST = 8,
    LUCIORA_GPU_BUFFER_COPY_SRC = 16,
    LUCIORA_GPU_BUFFER_VERTEX = 32,
    LUCIORA_GPU_BUFFER_INDEX = 64,
    LUCIORA_GPU_BUFFER_UNIFORM = 128,
    LUCIORA_GPU_BUFFER_TEXEL = 256,
    LUCIORA_GPU_BUFFER_INDIRECT = 512,
    LUCIORA_GPU_BUFFER_FENCE_ROTATED = 1024};

// IDs are nonzero and scoped to the frame epoch.
LUCIORA_GPU_ENUM(luciora_gpu_material_mode){
    LUCIORA_GPU_MATERIAL_OPAQUE = 0,
    LUCIORA_GPU_MATERIAL_CUTOUT = 1,
    LUCIORA_GPU_MATERIAL_TRANSLUCENT = 2};

LUCIORA_GPU_ENUM(luciora_gpu_terrain_mesh_layout_flags){
    LUCIORA_GPU_TERRAIN_LAYOUT_FINITE_BOUNDS = 1u,
    LUCIORA_GPU_TERRAIN_LAYOUT_WIREFRAME_GROUPS = 2u,
    // For CUTOUT, counts describe contiguous source-order runs. Bits [8,29) name each run's face (0..6).
    LUCIORA_GPU_TERRAIN_LAYOUT_ORDERED_RANGES = 4u,
    // Position is an exactly representable float16x4, followed by the original color, UV and light.
    LUCIORA_GPU_TERRAIN_LAYOUT_COMPACT_POSITION = 8u,
    // Three bits per source-order quad. Used only for unchanged, back-face-culled CUTOUT draws.
    LUCIORA_GPU_TERRAIN_LAYOUT_CUTOUT_FACES = 16u,
    LUCIORA_GPU_TERRAIN_LAYOUT_PACKED = 32u,
    // Packed cutout and translucent coverage. Unspecified cutouts can
    // contain both classes. Unspecified translucent meshes filter only.
    LUCIORA_GPU_TERRAIN_LAYOUT_HAS_FILTERS = 64u,
    LUCIORA_GPU_TERRAIN_LAYOUT_HAS_BLOCKERS = 128u,
    // No face in this packed mesh references a material companion sprite.
    LUCIORA_GPU_TERRAIN_LAYOUT_INTRINSIC = 1u << 29};

LUCIORA_GPU_ENUM(luciora_gpu_frame_flags){
    LUCIORA_GPU_FRAME_RGSS = 1,
    LUCIORA_GPU_FRAME_IMPROVED_TRANSPARENCY = 4,
    LUCIORA_GPU_FRAME_WIREFRAME = 128,
    LUCIORA_GPU_FRAME_REUSE_VISIBLE = 256,
    LUCIORA_GPU_FRAME_REUSE_INSTANCES = 512,
    LUCIORA_GPU_FRAME_INSTANCE_POOL = 1024,
    // One bit per layer whose vertex shader can move geometry outside the baked face bounds.
    LUCIORA_GPU_FRAME_TERRAIN_COMPAT_SOLID = 2048,
    LUCIORA_GPU_FRAME_TERRAIN_COMPAT_CUTOUT = 4096,
    LUCIORA_GPU_FRAME_TERRAIN_COMPAT_TRANSLUCENT = 8192,
    LUCIORA_GPU_FRAME_TERRAIN_VISIBLE_IDS = 16384,
    LUCIORA_GPU_FRAME_TERRAIN_LOGICAL_SOLID = 32768,
    LUCIORA_GPU_FRAME_TERRAIN_LOGICAL_CUTOUT = 65536,
    LUCIORA_GPU_FRAME_TERRAIN_LOGICAL_TRANSLUCENT = 131072,
    LUCIORA_GPU_FRAME_TERRAIN_CASTERS = 262144};

// Column-major shader constants in common/per_view.hlsli.
LUCIORA_GPU_ENUM(luciora_gpu_world_view_flags){
    LUCIORA_GPU_WORLD_VIEW_SKY = 1,
    LUCIORA_GPU_WORLD_VIEW_OIT = 2,
    LUCIORA_GPU_WORLD_VIEW_WATER = 4,
    LUCIORA_GPU_WORLD_VIEW_OUTLINE = 8,
    LUCIORA_GPU_WORLD_VIEW_GIZMO_DEPTH = 16,
    LUCIORA_GPU_WORLD_VIEW_CLOUDS = 32,
    LUCIORA_GPU_WORLD_VIEW_WIREFRAME = 64,
    LUCIORA_GPU_WORLD_VIEW_HAND = 128,
    LUCIORA_GPU_WORLD_VIEW_MOTES = 256,
    LUCIORA_GPU_WORLD_VIEW_FEWER_MOTES = 512};

LUCIORA_GPU_ENUM(luciora_gpu_world_environment){
    LUCIORA_GPU_WORLD_ENV_NONE = 0,
    LUCIORA_GPU_WORLD_ENV_SURFACE = 1,
    LUCIORA_GPU_WORLD_ENV_END = 2,
    LUCIORA_GPU_WORLD_ENV_NETHER = 3};

LUCIORA_GPU_ENUM(luciora_gpu_world_medium){
    LUCIORA_GPU_WORLD_AIR = 0,
    LUCIORA_GPU_WORLD_WATER = 1,
    LUCIORA_GPU_WORLD_DENSE_FOG = 2};

LUCIORA_GPU_ENUM(luciora_gpu_world_frame_flags){
    LUCIORA_GPU_WORLD_CLEAR = 1,
    LUCIORA_GPU_WORLD_SKY = 2,
    LUCIORA_GPU_WORLD_MAIN = 4,
    LUCIORA_GPU_WORLD_HAS_VIEW_MODEL = 8};

LUCIORA_GPU_ENUM(luciora_gpu_world_instance_domain){
    LUCIORA_GPU_WORLD_ENTITY,
    LUCIORA_GPU_WORLD_PARTICLE,
    LUCIORA_GPU_WORLD_SHADOW};

LUCIORA_GPU_ENUM(luciora_gpu_world_item_kind){
    LUCIORA_GPU_WORLD_DYNAMIC_DRAW,
    LUCIORA_GPU_WORLD_INSTANCE_BATCH};

LUCIORA_GPU_ENUM(luciora_gpu_world_draw_origin){
    LUCIORA_GPU_WORLD_ORIGIN_NATIVE,
    LUCIORA_GPU_WORLD_ORIGIN_VANILLA,
    LUCIORA_GPU_WORLD_ORIGIN_OVERRIDDEN_VANILLA,
    LUCIORA_GPU_WORLD_ORIGIN_CUSTOM};

LUCIORA_GPU_ENUM(luciora_gpu_batch_flags){
    LUCIORA_GPU_BATCH_MEASURE = 1,
    LUCIORA_GPU_BATCH_BORROW_POOLED = 2};

LUCIORA_GPU_ENUM(luciora_gpu_submit_flags){
    LUCIORA_GPU_SUBMIT_FLAG_DEVICE_LOST = 1u,
    LUCIORA_GPU_SUBMIT_FLAG_TERMINAL_ERROR = 2u};

LUCIORA_GPU_ENUM(luciora_gpu_telemetry_flags){
    LUCIORA_GPU_TELEMETRY_HAS_GPU_NS = 1,
    LUCIORA_GPU_TELEMETRY_HAS_DRIVER_LATENCY = 2,
    LUCIORA_GPU_TELEMETRY_PASS_OVERFLOW = 4};

typedef struct luciora_gpu_runtime luciora_gpu_runtime;
typedef struct luciora_gpu_renderer luciora_gpu_renderer;
typedef struct luciora_gpu_texture luciora_gpu_texture;
typedef struct luciora_gpu_buffer luciora_gpu_buffer;
typedef struct luciora_gpu_pipeline luciora_gpu_pipeline;
typedef struct luciora_gpu_query_pool luciora_gpu_query_pool;

// Strings are UTF-8, zero-terminated and stored inline; no allocation crosses this ABI.
typedef struct luciora_gpu_abi_info {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t pointer_size;
    uint32_t flags;  // bit 0: dirty RadRay; bit 1: static CRT; bit 2: mimalloc enabled.
    uint64_t shader_toolchain;
    char build_id[72];
    char radray_commit[48];
    char configuration[16];
    char platform[24];
    char toolchain[64];
} luciora_gpu_abi_info;

typedef struct luciora_gpu_env_desc {
    uint32_t struct_size;
    luciora_gpu_backend backend;
    luciora_gpu_env_flags flags;
    // Borrowed absolute UTF-8 path to DXC on Windows or to the shader worker next to DXC on Linux.
    const char* compiler_worker_path;
} luciora_gpu_env_desc;

LUCIORA_GPU_ENUM(luciora_gpu_surface_type){
    LUCIORA_GPU_SURFACE_NONE = 0,
    LUCIORA_GPU_SURFACE_WIN32 = 1,
    LUCIORA_GPU_SURFACE_WAYLAND = 3,
    LUCIORA_GPU_SURFACE_XLIB = 4};

typedef struct luciora_gpu_surface_handle {
    luciora_gpu_surface_type surface_type;
    uint32_t reserved;
    uint64_t display, window;
} luciora_gpu_surface_handle;

LUCIORA_GPU_ENUM(luciora_gpu_surface_state_flags){
    LUCIORA_GPU_SURFACE_STATE_VISIBLE = 1u,
    LUCIORA_GPU_SURFACE_STATE_VSYNC = 2u,
    LUCIORA_GPU_SURFACE_STATE_ALLOW_TEARING = 4u,
    LUCIORA_GPU_SURFACE_STATE_RECREATE = 8u,
    LUCIORA_GPU_SURFACE_STATE_HIDDEN = 16u,
    LUCIORA_GPU_SURFACE_STATE_LOW_LATENCY = 32u,
    LUCIORA_GPU_SURFACE_STATE_DISABLE_PACING = 64u,
    LUCIORA_GPU_SURFACE_STATE_REFLEX = 128u,
    LUCIORA_GPU_SURFACE_STATE_REFLEX_BOOST = 256u,
    LUCIORA_GPU_SURFACE_STATE_DISPLAY_CHANGED = 512u};

LUCIORA_GPU_ENUM(luciora_gpu_hdr_mode){LUCIORA_GPU_HDR_MODE_OFF = 0, LUCIORA_GPU_HDR_MODE_AUTO, LUCIORA_GPU_HDR_MODE_SCRGB, LUCIORA_GPU_HDR_MODE_HDR10};
LUCIORA_GPU_ENUM(luciora_gpu_display_mode){LUCIORA_GPU_DISPLAY_SDR = 0, LUCIORA_GPU_DISPLAY_SCRGB, LUCIORA_GPU_DISPLAY_HDR10};
typedef struct luciora_gpu_hdr_config {
    luciora_gpu_hdr_mode hdr_mode;
    float peak_nits, paper_white_nits, ui_nits;  // Zero selects the display default.
} luciora_gpu_hdr_config;
typedef struct luciora_gpu_display_status {
    luciora_gpu_display_mode output_mode;
    uint32_t hdr_supported;
    float sdr_white_nits, peak_nits;
    float effective_paper_white_nits, effective_peak_nits, effective_ui_nits;
} luciora_gpu_display_status;

LUCIORA_GPU_ENUM(luciora_gpu_latency_marker){
    LUCIORA_GPU_LATENCY_SIMULATION_START, LUCIORA_GPU_LATENCY_SIMULATION_END, LUCIORA_GPU_LATENCY_RENDER_SUBMIT_START, LUCIORA_GPU_LATENCY_RENDER_SUBMIT_END,
    LUCIORA_GPU_LATENCY_PRESENT_START, LUCIORA_GPU_LATENCY_PRESENT_END, LUCIORA_GPU_LATENCY_INPUT_SAMPLE, LUCIORA_GPU_LATENCY_TRIGGER_FLASH};

LUCIORA_GPU_ENUM(luciora_gpu_pacing_flags){LUCIORA_GPU_PACING_REFLEX_SLEPT = 1u};

typedef struct luciora_gpu_pacing_result {
    uint64_t frame_id;
    uint32_t flags, reserved;
} luciora_gpu_pacing_result;

typedef struct luciora_gpu_surface_state {
    uint32_t width, height, flags, back_buffer_count;  // 0 selects the RadRay default; manual values are 2 and 3.
    uint32_t minimum_interval_us;
} luciora_gpu_surface_state;

typedef struct luciora_gpu_runtime_desc {
    uint32_t struct_size, reserved;
    luciora_gpu_surface_handle compatible_surface;
} luciora_gpu_runtime_desc;

typedef struct luciora_gpu_device_info {
    uint32_t struct_size;
    luciora_gpu_backend backend;
    uint32_t device_type, vendor_id;  // 0 unknown, 1 integrated, 2 discrete, 3 software.
    uint64_t uniform_offset_alignment;
    uint32_t max_texture_size, max_color_attachments;
    float max_anisotropy;
    uint32_t flags;  // Bit 0: active renderer has the optional terrain wireframe pipelines.
    char name[256], vendor[64], driver[128];
    uint64_t max_buffer_size, max_uniform_buffer_range, max_storage_buffer_range;
    uint64_t storage_offset_alignment, texel_offset_alignment, buffer_copy_offset_alignment, texture_placement_alignment;
    uint32_t texture_pitch_alignment, max_texture_1d, max_texture_3d, max_array_layers;
    uint32_t max_vertex_bindings, max_push_constant_bytes, max_draw_indirect_count, timestamp_valid_bits;
    uint64_t timestamp_frequency;
    double timestamp_period_ns;
    uint64_t host_coherent_atom_size;
} luciora_gpu_device_info;

// Pack bytes are borrowed only during luciora_gpu_create_renderer; no pointer is retained.
typedef struct luciora_gpu_renderer_desc {
    uint32_t struct_size, flags;
    const void* shader_pack;
    uint64_t shader_pack_size;
} luciora_gpu_renderer_desc;

typedef struct luciora_gpu_shader_source {
    const char* logical_name;
    const uint8_t* data;
    uint64_t size;
} luciora_gpu_shader_source;

typedef struct luciora_gpu_shader_pack_compile_desc {
    uint32_t struct_size;
    uint32_t source_count;
    const char* descriptor_json;
    const luciora_gpu_shader_source* sources;
    const char* const* include_dirs;
    uint32_t include_count;
    uint32_t reserved;
    const char* output_path;  // Caller-owned temporary file, published after success.
} luciora_gpu_shader_pack_compile_desc;

typedef struct luciora_gpu_shader_pack_bytes {
    const void* data;
    uint64_t size;
} luciora_gpu_shader_pack_bytes;

typedef struct luciora_gpu_pass_layout luciora_gpu_pass_layout;

LUCIORA_GPU_ENUM(luciora_gpu_attachment_aspect){
    LUCIORA_GPU_ASPECT_COLOR = 1u,
    LUCIORA_GPU_ASPECT_DEPTH = 2u,
    LUCIORA_GPU_ASPECT_STENCIL = 4u};

typedef struct luciora_gpu_tiled_attachment_desc {
    luciora_gpu_pixel_format format;
    uint32_t samples;
} luciora_gpu_tiled_attachment_desc;

typedef struct luciora_gpu_tiled_attachment_ref {
    uint32_t attachment; /* UINT32_MAX denotes an unused slot. */
    uint32_t aspects;
    uint32_t read_only;
    uint32_t reserved;
} luciora_gpu_tiled_attachment_ref;

typedef struct luciora_gpu_tiled_stage_desc {
    const luciora_gpu_tiled_attachment_ref* colors;
    const luciora_gpu_tiled_attachment_ref* resolves;
    const luciora_gpu_tiled_attachment_ref* inputs;
    const uint32_t* preserves;
    uint32_t color_count, input_count, preserve_count, view_mask;
    luciora_gpu_tiled_attachment_ref depth_stencil;
} luciora_gpu_tiled_stage_desc;

typedef struct luciora_gpu_pass_layout_desc {
    uint32_t struct_size, flags;
    const luciora_gpu_tiled_attachment_desc* attachments;
    uint32_t attachment_count, stage_count;
    const luciora_gpu_tiled_stage_desc* stages;
} luciora_gpu_pass_layout_desc;

typedef struct luciora_gpu_pipeline_desc {
    uint32_t struct_size, word_count;
    const char* program;
    const uint32_t* words;
    /* Optional pre-imported SPIR-V stage, matched against the paired program. */
    const uint32_t* pixel_local_words;
    uint32_t pixel_local_word_count, subpass_index;
    /* When material and both pack fields are zero, resolve program from the immutable default pack. */
    const void* shader_pack;
    uint64_t shader_pack_size;
    uint64_t material;
    const char* light_mode;
    const char* variant;
    uint64_t keyword_mask;
    luciora_gpu_pass_layout* pass_layout;
} luciora_gpu_pipeline_desc;

typedef struct luciora_gpu_texture_desc {
    uint32_t struct_size, width, height, mip_levels;
    luciora_gpu_pixel_format format;
    uint32_t array_layers, flags, reserved;
} luciora_gpu_texture_desc;

typedef struct luciora_gpu_texture_upload_desc {
    uint32_t struct_size, mip_level;
    luciora_gpu_texture* texture;
    uint32_t x, y, width, height, row_pitch, array_layer;
    const void* pixels;
    uint64_t byte_size;
} luciora_gpu_texture_upload_desc;

typedef struct luciora_gpu_texture_sampling {
    uint32_t base_mip, mip_count;
    float max_lod;
    uint32_t max_anisotropy;
} luciora_gpu_texture_sampling;

typedef struct luciora_gpu_buffer_desc {
    uint32_t struct_size, usage;
    uint64_t size;
    const void* initial;
} luciora_gpu_buffer_desc;

typedef struct luciora_gpu_buffer_result {
    luciora_gpu_buffer* buffer;
    void* mapped;
} luciora_gpu_buffer_result;

typedef struct luciora_gpu_mapped_range {
    luciora_gpu_buffer* buffer;
    uint64_t offset, length;
} luciora_gpu_mapped_range;

typedef struct luciora_gpu_terrain_mesh_layout {
    uint32_t group_quad_counts[7];
    uint32_t flags;
    float minimum[3];
    float maximum[3];
    const uint8_t* original_quad_groups;
    uint32_t original_quad_groups_bytes;
    uint32_t packed_bytes;
} luciora_gpu_terrain_mesh_layout;

typedef struct luciora_gpu_mesh_update {
    uint64_t id;
    const void* vertices;
    uint32_t vertex_count;
    luciora_gpu_material_mode layer;
    const luciora_gpu_terrain_mesh_layout* layout;
} luciora_gpu_mesh_update;

typedef struct luciora_gpu_index_update {
    uint64_t mesh_id;
    const void* indices;
    uint32_t count, index_stride;  // 0 and 4 select 32-bit, 2 selects 16-bit.
} luciora_gpu_index_update;

typedef struct luciora_gpu_instance {
    int32_t origin[3];
    uint32_t fade_start_ms;
} luciora_gpu_instance;

// UINT32_MAX requests all groups. Explicit masks intersect native conservative face culling.
// LUCIORA_GPU_FRAME_TERRAIN_CASTERS allows a zero mask for a shadow-only placement.
typedef struct luciora_gpu_visible_item {
    uint64_t mesh;
    uint32_t element_mask, sort_key, first_instance, instance_count;
} luciora_gpu_visible_item;

// With LUCIORA_GPU_FRAME_TERRAIN_VISIBLE_IDS the visible array is followed by one ID pair per item. UINT32_MAX first_instance marks a section with no current MC draw.
typedef struct luciora_gpu_terrain_draw_ids {
    uint32_t base_vertex, first_instance;
} luciora_gpu_terrain_draw_ids;

typedef struct luciora_gpu_terrain_view_desc {
    uint32_t struct_size, flags;
    uint64_t epoch, output_sequence;
    const luciora_gpu_index_update* indices;
    const luciora_gpu_mesh_update* meshes;
    const uint64_t* removed_meshes;
    const luciora_gpu_visible_item* visible;
    const luciora_gpu_instance* instances;
    uint32_t index_count, mesh_count, removed_mesh_count, visible_count, instance_count;
    float projection[16], view[16];
    int32_t camera_block[3];
    float camera_fraction[3], fog_color[4], fog_distances[4];
    uint64_t visible_version, origins_version, instances_version;
    // In pool mode instances[i] replaces instance_slots[i]. A zero base resets the view's table.
    const uint32_t* instance_slots;
    uint32_t instance_capacity, instance_reserved;
    uint64_t instance_base_version;
    uint32_t fade_now_ms, fade_duration_ms;
} luciora_gpu_terrain_view_desc;

typedef struct luciora_gpu_water_wake {
    float position[3];  // relative to the eye
    uint32_t motion;    // horizontal m/s (snorm8 x 2, range +/-12), beam (unorm8, range 0..4), vertical impulse (unorm8)
} luciora_gpu_water_wake;

typedef struct luciora_gpu_world_state {
    float projection[16], view_rotation[16], inverse_view_rotation[16];
    int32_t camera_block[3];
    uint32_t flags;
    float camera_fraction[3], partial_tick;
    float fog_color[4], fog_distances[4], clear_color[4], sky_angles[4], weather[4], relative_border[4];
    uint32_t cloud_color, border_tint, cloud_range, weather_radius;
    float sky_color_flash[4];
    float sky_fog_end, cloud_fog_end;
    uint32_t environment, medium;
    // Normalized biome weights. The remainder is temperate daylight.
    float climate[4];    // jungle, desert, snow, blossom; in the Nether: warped, soul valley, basalt, crimson
    float landscape[4];  // coast, marsh, savanna, highland
    float seconds, rainfall, thunder, night_vision;
    float sky_light, block_light, moon_phase, sea_level;
    float water_tint[3], turbidity;
    float surface_y, lens_water, wetness, precipitation;  // surface relative to eye, precipitation -1 snow / 0 dry / 1 rain
    float darkness, blindness;
    uint32_t immersion, wake_count;  // 1 lava, 2 powder snow
    luciora_gpu_water_wake wakes[8];
    float flash[4];  // Unit direction towards the transient sky source and linear strength, zero when inactive.
} luciora_gpu_world_state;

enum luciora_gpu_light_flag {
    LUCIORA_GPU_LIGHT_DYNAMIC = 1,
    LUCIORA_GPU_LIGHT_HELD = 2,
    LUCIORA_GPU_LIGHT_FLAME = 4,
    LUCIORA_GPU_LIGHT_LAVA = 8,
    LUCIORA_GPU_LIGHT_LIGHTNING = 16,
    LUCIORA_GPU_LIGHT_BEAM = 32,
    LUCIORA_GPU_LIGHT_UNPROPAGATED = 64,
    // Lambertian disk normals, in the same order as the cube shadow faces.
    LUCIORA_GPU_LIGHT_DISK_POS_X = 1 << 7,
    LUCIORA_GPU_LIGHT_DISK_NEG_X = 2 << 7,
    LUCIORA_GPU_LIGHT_DISK_POS_Y = 3 << 7,
    LUCIORA_GPU_LIGHT_DISK_NEG_Y = 4 << 7,
    LUCIORA_GPU_LIGHT_DISK_POS_Z = 5 << 7,
    LUCIORA_GPU_LIGHT_DISK_NEG_Z = 6 << 7,
    LUCIORA_GPU_LIGHT_DISK_MASK = 7 << 7,
    LUCIORA_GPU_LIGHT_BLACKBODY = 1 << 10,
    LUCIORA_GPU_LIGHT_ORIENTED = 1 << 11
};

// An oriented beam packs an octahedral unit axis into bits [12,21] (X)
// and [22,31] (Y), signed normalized in [-511,511]. Other beams point up.
#define LUCIORA_GPU_LIGHT_AXIS_MASK 0xfffff000u

// A flame on a one-sided disk stores its phase as a 16-bit fraction
// of a turn in flags [12,27]. Its phase field always holds the radius.
#define LUCIORA_GPU_LIGHT_DISK_SEED_MASK 0x0ffff000u

// Relative to the same integral camera block and fractional eye as luciora_gpu_world_state.
// Radiant intensity is linear Rec.709, multiplied by the normalized RGB tint.
// LUCIORA_GPU_LIGHT_BLACKBODY interprets tint as a nominal temperature in kelvins
// (1000 through 4000). Flame modulation is evaluated during the light upload.
typedef struct luciora_gpu_world_light {
    float position[3], radius;
    uint32_t tint;
    float intensity;
    uint32_t flags;
    // Point flame phase in radians, beam half-length or disk radius. The sphere
    // radius includes the beam or disk extent for conservative clustering.
    float phase;
} luciora_gpu_world_light;

// 7^3 sections centred on the camera block section. X varies fastest,
// followed by Z and Y, for both section and cell indices within a section.
typedef struct luciora_gpu_volume_section {
    uint32_t opaque[128];  // One bit per full, light-blocking cube
    uint32_t media[64];    // 4 m cells: sums of 8 sky, block, water samples, then biome | 0x80 (valid)
} luciora_gpu_volume_section;

typedef struct luciora_gpu_wake_boundary {
    int32_t entity;
    uint32_t water[24];  // 24 x 24 exposed water cells, origin floor(wake.xz) - 12
} luciora_gpu_wake_boundary;

typedef struct luciora_gpu_water_section {
    // Two words per X + 16*Z column. Each nibble is a dry cell (0) or
    // the exposed fluid height in ninths, ordered from bottom to top.
    uint32_t levels[512];
    // One record per 4x4x4 tile in X,Z,Y order. Uniform tiles store
    // 0xTTRRGGBB directly (TT = UNORM8 turbidity). Mixed tiles store
    // absolute offsets in words into the packed volume detail stream.
    uint32_t optics[64];
    // Byte X + 16*Z: exposed top cell Y + 1 (1..16), or 0 for no
    // exposed water. Bit 5 allows liquid rainfall at the exposed cell.
    uint32_t exposure[64];
    // Two bits per tile. 0 uniform, 1 two colours then 64 1-bit indices,
    // 2 four colours then 64 2-bit indices, 3 direct 64-word X,Z,Y array.
    uint32_t optics_mode[4];
} luciora_gpu_water_section;

typedef struct luciora_gpu_world_volume {
    luciora_gpu_volume_section sections[7 * 7 * 7];
    luciora_gpu_wake_boundary boundaries[8];  // matches luciora_gpu_world_state::wakes
    // Nonzero offsets are in words from the beginning of the packed GPU volume.
    // Each detailed section starts with 256 rows (16-bit X mask | 16-bit record
    // offset), followed by one section-relative profile offset per occupied cell.
    // A profile is 0xNNRRGGBB (linear survival per unit of material
    // before Fresnel, zero is opaque), then NN boxes. Bits 30..31 of
    // the first box select glass, ice, slime or honey in that order.
    uint32_t detail_offset[7 * 7 * 7];
    uint32_t detail_words;  // includes mixed water tiles, bubble cells and optional reflection sections
    // Dense 16^3 return samples for the occupied slots of the central 3^3
    // sections in X,Z,Y order. The base is absolute, in 32-bit words.
    // Fluid samples contain sky4, block4 and wet1 (low to high). A solid
    // begins with 10, reserved2, emission4 and sqrt-RGB8, or with 11,
    // emission4, sRGB444 biome tint and a 14-bit material index.
    // After all samples come material records with six faces in the order
    // -Y,+Y,-Z,+Z,-X,+X. Each face stores atlas origin XY16, extent WH16
    // and (swapUV, flipU, flipV, tinted) from the low bit. Zero extent
    // selects sqrt-RGB8 in the third word instead of an atlas lookup.
    uint32_t reflection_mask, reflection_base;
    // Immediately before reflection_base or end of detail. Each cell
    // packs section-grid X, Z, Y in seven bits each and drag_down in bit 21.
    uint32_t bubble_count;
    uint32_t water_index[7 * 7 * 7];  // one-based index into water_sections, zero for dry sections
    uint32_t water_count;
} luciora_gpu_world_volume;

typedef struct luciora_gpu_world_rect {
    int32_t x, y;
    uint32_t width, height;
} luciora_gpu_world_rect;

typedef struct luciora_gpu_world_target {
    luciora_gpu_texture* texture;
    uint32_t mip, layer;
} luciora_gpu_world_target;

typedef struct luciora_gpu_world_binding {
    uint64_t resource, offset, size;
    uint8_t kind, format;
    uint16_t slot;
    uint32_t routing;
    luciora_gpu_texture_sampling sampling;
} luciora_gpu_world_binding;

typedef struct luciora_gpu_world_bindings {
    const luciora_gpu_world_binding* entries;
    const uint8_t* push;
    uint32_t count, push_bytes;
} luciora_gpu_world_bindings;

typedef struct luciora_gpu_world_dynamic_draw {
    luciora_gpu_pipeline* pipeline;
    luciora_gpu_world_bindings bindings;
    luciora_gpu_world_rect scissor;
    uint32_t kind, count, instances, first, first_instance;
    int32_t base_vertex;
} luciora_gpu_world_dynamic_draw;

typedef struct luciora_gpu_world_mesh_run {
    int32_t mesh_id;
    uint32_t first_instance, instance_count, reserved;
} luciora_gpu_world_mesh_run;

typedef struct luciora_gpu_world_instance_batch {
    luciora_gpu_pipeline* pipeline;
    luciora_gpu_world_bindings bindings;
    luciora_gpu_world_rect scissor;
    const luciora_gpu_world_mesh_run* runs;
    uint64_t upload_offset;
    uint32_t run_count, instance_count, instance_stride;
    luciora_gpu_world_instance_domain domain;
    uint32_t oit_stage_mask, reserved;
} luciora_gpu_world_instance_batch;

// The order of entries within one queue is the order in which they were collected.
typedef struct luciora_gpu_ordered_world_item {
    luciora_gpu_world_item_kind kind;
    uint32_t index, queue;
    luciora_gpu_world_draw_origin origin;
    luciora_gpu_world_rect viewport;
} luciora_gpu_ordered_world_item;

typedef struct luciora_gpu_world_terrain_sampler {
    luciora_gpu_texture* texture;
    luciora_gpu_texture_sampling sampling;
    uint32_t sampler_flags, reserved;
} luciora_gpu_world_terrain_sampler;

// Indexed by terrain stage (solid, cutout, translucent and the three OIT stages).
typedef struct luciora_gpu_world_terrain_override {
    luciora_gpu_pipeline* pipeline;
    luciora_gpu_world_bindings bindings;
} luciora_gpu_world_terrain_override;

typedef struct luciora_gpu_world_terrain {
    luciora_gpu_world_terrain_sampler atlas, light;
    luciora_gpu_world_terrain_override stages[6];
    uint32_t view_index, stage_mask;
    luciora_gpu_world_rect scissors[6], viewports[6];
} luciora_gpu_world_terrain;

// Model instances reference this table with a one-based index at byte 72.
// Row-major previous local-to-camera-relative affine transform and atlas UV offset/scale.
typedef struct luciora_gpu_world_part {
    float previous[12], atlas[4];
} luciora_gpu_world_part;

typedef struct luciora_gpu_world_frame_desc {
    uint32_t struct_size, flags;
    luciora_gpu_world_rect area;
    luciora_gpu_world_target color, depth, entity_outline;
    const luciora_gpu_world_state* view;
    float view_model_projection[16];
    const luciora_gpu_world_terrain* terrain;
    const luciora_gpu_world_dynamic_draw* draws;
    const luciora_gpu_world_instance_batch* instances;
    const luciora_gpu_ordered_world_item* items;
    uint32_t draw_count, instance_count, item_count, reserved;
    const luciora_gpu_world_light* lights;
    uint32_t light_count, part_count;
    const luciora_gpu_world_part* parts;
    const luciora_gpu_world_volume* volume;
    const luciora_gpu_water_section* water_sections;  // volume->water_count records when present
    // Packed after water on upload. Each box stores six 5-bit coordinates in
    // 1/32 block units, XYZ lower bound then XYZ inclusive upper bound.
    const uint32_t* volume_detail;  // volume->detail_words words when present
} luciora_gpu_world_frame_desc;

typedef struct luciora_gpu_timestamp_write {
    luciora_gpu_query_pool* pool;
    uint32_t slot, reserved;
} luciora_gpu_timestamp_write;

typedef struct luciora_gpu_query_sample {
    uint64_t sequence, ticks;
} luciora_gpu_query_sample;  // Zero sequence denotes an unavailable slot.

typedef struct luciora_gpu_batch_desc {
    uint32_t struct_size, flags;
    luciora_gpu_surface_state surface;
    const void* commands;
    uint64_t command_bytes;
    const void* uploads;
    uint64_t upload_bytes;
    const void* instance_uploads;
    uint64_t instance_upload_bytes;
    const luciora_gpu_mapped_range* dirty_ranges;
    uint32_t dirty_count, reserved;
    const luciora_gpu_terrain_view_desc* views;
    uint32_t view_count, view_reserved;
    const luciora_gpu_timestamp_write* queries;
    uint32_t query_count, query_reserved;
    const luciora_gpu_world_frame_desc* worlds;
    uint32_t world_count, world_reserved;
    uint64_t host_submit_ns;    // Optional host monotonic timestamp at entry, for measured batches.
    uint64_t latency_frame_id;  // Input frame associated with the presentation batch, zero if absent.
} luciora_gpu_batch_desc;

typedef struct luciora_gpu_wait_result {
    uint64_t consumed_sequence, submitted_sequence, completed_sequence, presented_frames;
    uint32_t flags, reserved;
} luciora_gpu_wait_result;

typedef struct luciora_gpu_submit_result {
    uint64_t sequence;
    luciora_gpu_wait_result progress;
} luciora_gpu_submit_result;

// Opt-in measurement: completed GPU sequence/time, current wait/prepare/RDG/present wall times, all nanoseconds.
typedef struct luciora_gpu_frame_metrics {
    uint64_t terrain_upload_bytes, texture_upload_bytes, scene_upload_bytes;
    uint64_t terrain_records, terrain_calls, scene_calls, bind_calls;
    uint64_t vertex_capacity, index_capacity, geometry_allocated;
    uint64_t slot_index, linear_initial_bytes, linear_overflow_calls, linear_overflow_bytes, scratch_growth_calls, scratch_growth_bytes;
    uint64_t staging_used, staging_capacity, dynamic_used, dynamic_capacity;
    uint64_t terrain_plan_ns, terrain_record_ns;
    uint64_t depth_plan_ns, depth_record_ns, depth_calls, depth_records;
    uint64_t rigid_quads, particle_quads;
    // Main view only. Sum IndexCount across the submitted indirect arguments, excluding depth replays.
    uint64_t solid_indices, cutout_indices, solid_records, cutout_records;
} luciora_gpu_frame_metrics;

// Repeated RDG passes with the same name are summed within each batch.
// An unrepresentable name or exhausted table sets LUCIORA_GPU_TELEMETRY_PASS_OVERFLOW.
#define LUCIORA_GPU_PASS_CAPACITY 96u
typedef struct luciora_gpu_pass_timing {
    uint64_t gpu_ns;
    char name[40];
} luciora_gpu_pass_timing;

typedef struct luciora_gpu_batch_telemetry {
    uint64_t sequence;
    uint32_t flags, pass_count;
    uint64_t gpu_ns, wait_ns, prepare_ns, rdg_ns, present_ns;
    luciora_gpu_frame_metrics metrics;
    uint64_t host_present_start_ns;  // Successful Present call entry on the host clock, or zero.
    uint64_t driver_render_queue_ns, driver_pc_latency_ns;
    luciora_gpu_pass_timing passes[LUCIORA_GPU_PASS_CAPACITY];
} luciora_gpu_batch_telemetry;

#ifdef __cplusplus
extern "C" {
#endif

LUCIORA_API uint32_t luciora_gpu_get_abi_version(void) LUCIORA_GPU_NOEXCEPT;

// Status-returning calls return only OK/FAILED; failures are logged where detected.
// Internal invariant violations and unexpected C++ exceptions log and abort.
// Query failure leaves info unchanged.
LUCIORA_API luciora_status luciora_gpu_query_abi(luciora_gpu_abi_info* info, uint32_t capacity) LUCIORA_GPU_NOEXCEPT;

// One environment per loaded library. Duplicate initialization fails without changing it.
// Creates no GPU device. D3D12 validation requires initialization before host graphics.
// All lifecycle calls are serialized on the environment's initializing thread.
LUCIORA_API luciora_status luciora_gpu_init_env(const luciora_gpu_env_desc* desc) LUCIORA_GPU_NOEXCEPT;

// Fails and preserves the environment while a runtime is live. Uninitialized is OK.
// Success releases the factory/instance, but does not disable the D3D12 debug layer.
// Destroy the environment before unloading this library.
LUCIORA_API luciora_status luciora_gpu_destroy_env(void) LUCIORA_GPU_NOEXCEPT;

// Requires an initialized environment; at most one runtime may be active.
// Creation failure preserves the environment; runtime destruction allows recreation.
// Inputs are borrowed only for this call; buffers must not overlap. struct_size must
// equal sizeof(luciora_gpu_runtime_desc). A valid out_runtime is set to NULL on failure.
// No exception may cross this boundary.
LUCIORA_API luciora_status luciora_gpu_create_runtime(const luciora_gpu_runtime_desc* desc, luciora_gpu_runtime** out_runtime) LUCIORA_GPU_NOEXCEPT;

// Query failure leaves info unchanged. The buffer capacity is in bytes.
LUCIORA_API luciora_status luciora_gpu_query_device_info(luciora_gpu_runtime*, luciora_gpu_device_info*, uint32_t) LUCIORA_GPU_NOEXCEPT;

// NULL is a no-op. A live pointer must be destroyed exactly once, before library unload.
// All renderers must already have been successfully destroyed.
// Wrong owner/thread or a live renderer logs and aborts.
LUCIORA_API luciora_status luciora_gpu_destroy_runtime(luciora_gpu_runtime* runtime) LUCIORA_GPU_NOEXCEPT;

// Calls are serialized on the runtime owner thread. Failed creation clears the output handle.
LUCIORA_API luciora_status luciora_gpu_create_renderer(luciora_gpu_runtime*, const luciora_gpu_renderer_desc*, luciora_gpu_renderer**) LUCIORA_GPU_NOEXCEPT;

// Tag IDs are case-sensitive, nonzero, and local to one renderer. Reloading packs preserves the table.
LUCIORA_API luciora_status luciora_gpu_set_hdr_config(luciora_gpu_renderer*, const luciora_gpu_hdr_config*) LUCIORA_GPU_NOEXCEPT;
LUCIORA_API luciora_status luciora_gpu_get_display_status(luciora_gpu_renderer*, luciora_gpu_display_status*) LUCIORA_GPU_NOEXCEPT;
LUCIORA_API luciora_status luciora_gpu_set_active_world_renderer(luciora_gpu_renderer*, const char* id) LUCIORA_GPU_NOEXCEPT;
/* Replaces the named renderer's configuration atomically. An empty JSON object restores defaults. */
LUCIORA_API luciora_status luciora_gpu_configure_world_renderer(luciora_gpu_renderer*, const char* id, const char* json_utf8) LUCIORA_GPU_NOEXCEPT;

LUCIORA_API luciora_status luciora_gpu_destroy_renderer(luciora_gpu_renderer*) LUCIORA_GPU_NOEXCEPT;

// The host keeps the window and display alive until synchronous detach returns.
LUCIORA_API luciora_status luciora_gpu_attach_surface(luciora_gpu_renderer*, const luciora_gpu_surface_handle*) LUCIORA_GPU_NOEXCEPT;
LUCIORA_API luciora_status luciora_gpu_detach_surface(luciora_gpu_renderer*) LUCIORA_GPU_NOEXCEPT;

typedef struct luciora_gpu_shader_vertex_attr {
    const char* semantic;
    uint32_t semantic_len, index, component, width;
} luciora_gpu_shader_vertex_attr;

typedef struct luciora_gpu_shader_binding_info {
    const char* name;
    uint32_t name_len, group, slot, kind, count;
} luciora_gpu_shader_binding_info;

typedef struct luciora_gpu_shader_push_info {
    uint32_t id, bytes;
} luciora_gpu_shader_push_info;

typedef struct luciora_gpu_shader_interface_query {
    uint32_t struct_size;
    luciora_gpu_backend backend;
    const void* pack_data;
    uint64_t pack_size;
    const char* shader_id;
    const char* light_mode;
    const char* variant;
    uint64_t keyword_mask;

    uint32_t stage_mask, flags;
    uint32_t vertex_capacity, vertex_count;
    luciora_gpu_shader_vertex_attr* vertices;
    uint32_t binding_capacity, binding_count;
    luciora_gpu_shader_binding_info* bindings;
    uint32_t push_capacity, push_count;
    luciora_gpu_shader_push_info* pushes;
    uint32_t name_capacity, name_bytes;
    char* names;
    // Byte offset into pack_data and word count of the paired SPIR-V fragment, both zero if absent.
    uint32_t pixel_local_offset, pixel_local_word_count;
} luciora_gpu_shader_interface_query;

// Counts include the NUL terminators. With zero capacities only sizes are reported.
// Interface string pointers borrow the caller's names buffer until it is released.
LUCIORA_API luciora_status luciora_gpu_inspect_shader_pack(const void* pack_data, uint64_t pack_size, char* ids, uint32_t capacity, uint32_t* bytes, uint32_t* count) LUCIORA_GPU_NOEXCEPT;
LUCIORA_API luciora_status luciora_gpu_query_shader_interface(luciora_gpu_shader_interface_query* query) LUCIORA_GPU_NOEXCEPT;

LUCIORA_API luciora_status luciora_gpu_compile_shader_pack(const luciora_gpu_shader_pack_compile_desc* desc) LUCIORA_GPU_NOEXCEPT;

// Replaces the renderer extension set at its next batch boundary. Input bytes are borrowed for this call.
LUCIORA_API luciora_status luciora_gpu_replace_shader_packs(luciora_gpu_renderer*, const luciora_gpu_shader_pack_bytes*, uint32_t count) LUCIORA_GPU_NOEXCEPT;

// A material selects the currently staged definition. Release it after all tape references have been consumed.
LUCIORA_API luciora_status luciora_gpu_register_material(luciora_gpu_renderer*, const char* shader_id, uint64_t* handle) LUCIORA_GPU_NOEXCEPT;

LUCIORA_API luciora_status luciora_gpu_destroy_material(luciora_gpu_renderer*, uint64_t handle) LUCIORA_GPU_NOEXCEPT;

LUCIORA_API luciora_status luciora_gpu_create_pass_layout(luciora_gpu_renderer*, const luciora_gpu_pass_layout_desc*, luciora_gpu_pass_layout**) LUCIORA_GPU_NOEXCEPT;
LUCIORA_API luciora_status luciora_gpu_destroy_pass_layout(luciora_gpu_renderer*, luciora_gpu_pass_layout*) LUCIORA_GPU_NOEXCEPT;

LUCIORA_API luciora_status luciora_gpu_register_pipeline(luciora_gpu_renderer*, const luciora_gpu_pipeline_desc*, luciora_gpu_pipeline**) LUCIORA_GPU_NOEXCEPT;

LUCIORA_API luciora_status luciora_gpu_destroy_pipeline(luciora_gpu_renderer*, luciora_gpu_pipeline*) LUCIORA_GPU_NOEXCEPT;

// Resource handles belong to the creating renderer. Keep resources referenced by commands alive until consumed.
LUCIORA_API luciora_status luciora_gpu_create_texture(luciora_gpu_renderer*, const luciora_gpu_texture_desc*, luciora_gpu_texture**) LUCIORA_GPU_NOEXCEPT;

LUCIORA_API luciora_status luciora_gpu_upload_texture(luciora_gpu_renderer*, const luciora_gpu_texture_upload_desc*) LUCIORA_GPU_NOEXCEPT;

LUCIORA_API luciora_status luciora_gpu_destroy_texture(luciora_gpu_renderer*, luciora_gpu_texture* texture) LUCIORA_GPU_NOEXCEPT;

LUCIORA_API luciora_status luciora_gpu_create_buffer(luciora_gpu_renderer*, const luciora_gpu_buffer_desc*, luciora_gpu_buffer_result*) LUCIORA_GPU_NOEXCEPT;
LUCIORA_API luciora_status luciora_gpu_destroy_buffer(luciora_gpu_renderer*, luciora_gpu_buffer* buffer) LUCIORA_GPU_NOEXCEPT;

// User mesh IDs start at 16. Vertex bytes are copied during the call (24 B/vertex, quad-indexed).
LUCIORA_API luciora_status luciora_gpu_upsert_model_mesh(luciora_gpu_renderer*, int32_t mesh_id, const void* vertex_data, uint32_t vertex_bytes, uint32_t vertex_count, uint32_t index_count, uint32_t* out_page_id) LUCIORA_GPU_NOEXCEPT;

LUCIORA_API luciora_status luciora_gpu_remove_model_mesh(luciora_gpu_renderer*, int32_t mesh_id) LUCIORA_GPU_NOEXCEPT;

LUCIORA_API luciora_status luciora_gpu_create_query_pool(luciora_gpu_renderer*, uint32_t count, luciora_gpu_query_pool** pool) LUCIORA_GPU_NOEXCEPT;
LUCIORA_API luciora_status luciora_gpu_sync_query_pool(luciora_gpu_renderer*, luciora_gpu_query_pool* pool, uint32_t first, uint32_t count, luciora_gpu_query_sample*, luciora_gpu_wait_result*) LUCIORA_GPU_NOEXCEPT;
LUCIORA_API luciora_status luciora_gpu_destroy_query_pool(luciora_gpu_renderer*, luciora_gpu_query_pool* pool) LUCIORA_GPU_NOEXCEPT;

// Command records are eight-byte aligned. Dirty ranges are consumed during the call.
// With LUCIORA_GPU_BATCH_BORROW_POOLED all other descriptor tables and payloads are borrowed
// read-only until consumed_sequence reaches the packet sequence. Otherwise they are copied.
LUCIORA_API luciora_status luciora_gpu_submit_frame(luciora_gpu_renderer*, const luciora_gpu_batch_desc*, luciora_gpu_submit_result*) LUCIORA_GPU_NOEXCEPT;

LUCIORA_API luciora_status luciora_gpu_wait_submit(luciora_gpu_renderer*, uint64_t sequence, int64_t timeout_ns, luciora_gpu_wait_result* result) LUCIORA_GPU_NOEXCEPT;

LUCIORA_API luciora_status luciora_gpu_flush_renderer(luciora_gpu_renderer*, luciora_gpu_wait_result*) LUCIORA_GPU_NOEXCEPT;

LUCIORA_API luciora_status luciora_gpu_drain_telemetry(luciora_gpu_renderer*, luciora_gpu_batch_telemetry*, uint32_t capacity, uint32_t* out_count) LUCIORA_GPU_NOEXCEPT;

LUCIORA_API luciora_status luciora_gpu_wait_pacing(luciora_gpu_renderer*, const luciora_gpu_surface_state*, uint64_t timeout_ns, luciora_gpu_pacing_result*) LUCIORA_GPU_NOEXCEPT;
LUCIORA_API luciora_status luciora_gpu_mark_latency(luciora_gpu_renderer*, uint64_t frame_id, luciora_gpu_latency_marker marker) LUCIORA_GPU_NOEXCEPT;
#ifdef __cplusplus
}
#endif
#undef LUCIORA_GPU_ENUM
#undef LUCIORA_GPU_NOEXCEPT
