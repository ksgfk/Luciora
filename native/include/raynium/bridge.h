#pragma once

#include <stdint.h>
#include <stddef.h>

#if !defined(_WIN32)
#define RAYNIUM_API __attribute__((visibility("default")))
#elif defined(RAYNIUM_RUNTIME_EXPORTS)
#define RAYNIUM_API __declspec(dllexport)
#else
#define RAYNIUM_API __declspec(dllimport)
#endif
#define RN_ABI_VERSION 41u

// Every enum occupies the same 32-bit slot in C, C++ and FFM.
#ifdef __cplusplus
#define RN_ENUM(name) enum name : uint32_t
#define RN_NOEXCEPT noexcept
#else
#define RN_ENUM(name)      \
    typedef uint32_t name; \
    enum name##_values
#define RN_NOEXCEPT
#endif
RN_ENUM(rn_status){
    RN_STATUS_OK = 0,
    RN_STATUS_FAILED = 1};

RN_ENUM(rn_backend){
    RN_BACKEND_D3D12 = 1,
    RN_BACKEND_VULKAN = 2};

RN_ENUM(rn_env_flags){
    RN_ENV_VALIDATION = 1u,
    RN_ENV_SINGLE_THREAD = 2u};

RN_ENUM(rn_device_features){
    RN_DEVICE_WIREFRAME = 1u,
    RN_DEVICE_INDIRECT_DRAW = 2u,
    RN_DEVICE_INDIRECT_FIRST_INSTANCE = 4u,
    RN_DEVICE_TIMESTAMP_QUERIES = 8u,
    RN_DEVICE_PERSISTENT_MAPPING = 16u,
    RN_DEVICE_NARROW_QUADRILATERAL_LINES = 32u,
    RN_DEVICE_LOW_LATENCY = 64u};

// Zero selects auto. Forced direct and indirect are mutually exclusive.
RN_ENUM(rn_renderer_flags){
    RN_RENDERER_DIRECT = 1,
    RN_RENDERER_INDIRECT = 2};

RN_ENUM(rn_pixel_format){
    RN_PIXEL_RGBA8 = 0,
    RN_PIXEL_R8 = 1,
    RN_PIXEL_RGBA16F = 2,
    RN_PIXEL_RGBA32F = 3,
    RN_PIXEL_DEPTH32F = 4,
    RN_PIXEL_R8_SNORM = 5,
    RN_PIXEL_RG8_UNORM = 6,
    RN_PIXEL_RG8_SNORM = 7,
    RN_PIXEL_RGBA8_SNORM = 8,
    RN_PIXEL_R16_UNORM = 9,
    RN_PIXEL_R16_SNORM = 10,
    RN_PIXEL_RG16_UNORM = 11,
    RN_PIXEL_RG16_SNORM = 12,
    RN_PIXEL_RGBA16_UNORM = 13,
    RN_PIXEL_RGBA16_SNORM = 14,
    RN_PIXEL_R8_UINT = 15,
    RN_PIXEL_R8_SINT = 16,
    RN_PIXEL_RG8_UINT = 17,
    RN_PIXEL_RG8_SINT = 18,
    RN_PIXEL_RGBA8_UINT = 19,
    RN_PIXEL_RGBA8_SINT = 20,
    RN_PIXEL_R16_UINT = 21,
    RN_PIXEL_R16_SINT = 22,
    RN_PIXEL_RG16_UINT = 23,
    RN_PIXEL_RG16_SINT = 24,
    RN_PIXEL_RGBA16_UINT = 25,
    RN_PIXEL_RGBA16_SINT = 26,
    RN_PIXEL_R32_UINT = 27,
    RN_PIXEL_R32_SINT = 28,
    RN_PIXEL_RG32_UINT = 29,
    RN_PIXEL_RG32_SINT = 30,
    RN_PIXEL_RGBA32_UINT = 31,
    RN_PIXEL_RGBA32_SINT = 32,
    RN_PIXEL_R16_FLOAT = 33,
    RN_PIXEL_RG16_FLOAT = 34,
    RN_PIXEL_R32_FLOAT = 35,
    RN_PIXEL_RG32_FLOAT = 36,
    RN_PIXEL_RGB10A2_UNORM = 37,
    RN_PIXEL_RGB10A2_UINT = 38,
    RN_PIXEL_RG11B10_FLOAT = 39,
    RN_PIXEL_D32_FLOAT_S8_UINT = 40,
    RN_PIXEL_D24_UNORM_S8_UINT = 41,
    RN_PIXEL_D16_UNORM = 42};

RN_ENUM(rn_texture_flags){
    RN_TEXTURE_CUBE = 1,
    RN_TEXTURE_ATTACHMENT = 2,
    RN_TEXTURE_READBACK = 4,
    RN_TEXTURE_FRAME_LOCAL = 8};

RN_ENUM(rn_buffer_usage){
    RN_BUFFER_MAP_READ = 1,
    RN_BUFFER_MAP_WRITE = 2,
    RN_BUFFER_CLIENT_STORAGE = 4,
    RN_BUFFER_COPY_DST = 8,
    RN_BUFFER_COPY_SRC = 16,
    RN_BUFFER_VERTEX = 32,
    RN_BUFFER_INDEX = 64,
    RN_BUFFER_UNIFORM = 128,
    RN_BUFFER_TEXEL = 256,
    RN_BUFFER_INDIRECT = 512,
    RN_BUFFER_FENCE_ROTATED = 1024};

// IDs are nonzero and scoped to the frame epoch.
RN_ENUM(rn_material_mode){
    RN_MATERIAL_OPAQUE = 0,
    RN_MATERIAL_CUTOUT = 1,
    RN_MATERIAL_TRANSLUCENT = 2};

RN_ENUM(rn_terrain_mesh_layout_flags){
    RN_TERRAIN_LAYOUT_FINITE_BOUNDS = 1u,
    RN_TERRAIN_LAYOUT_WIREFRAME_GROUPS = 2u,
    // For CUTOUT, counts describe contiguous source-order runs. Bits [8,29) name each run's face (0..6).
    RN_TERRAIN_LAYOUT_ORDERED_RANGES = 4u,
    // Position is an exactly representable float16x4, followed by the original color, UV and light.
    RN_TERRAIN_LAYOUT_COMPACT_POSITION = 8u,
    // Three bits per source-order quad. Used only for unchanged, back-face-culled CUTOUT draws.
    RN_TERRAIN_LAYOUT_CUTOUT_FACES = 16u};

RN_ENUM(rn_frame_flags){
    RN_FRAME_RGSS = 1,
    RN_FRAME_IMPROVED_TRANSPARENCY = 4,
    RN_FRAME_WIREFRAME = 128,
    RN_FRAME_REUSE_VISIBLE = 256,
    RN_FRAME_REUSE_INSTANCES = 512,
    RN_FRAME_INSTANCE_POOL = 1024,
    // One bit per layer whose vertex shader can move geometry outside the baked face bounds.
    RN_FRAME_TERRAIN_COMPAT_SOLID = 2048,
    RN_FRAME_TERRAIN_COMPAT_CUTOUT = 4096,
    RN_FRAME_TERRAIN_COMPAT_TRANSLUCENT = 8192,
    RN_FRAME_TERRAIN_VISIBLE_IDS = 16384,
    RN_FRAME_TERRAIN_LOGICAL_SOLID = 32768,
    RN_FRAME_TERRAIN_LOGICAL_CUTOUT = 65536,
    RN_FRAME_TERRAIN_LOGICAL_TRANSLUCENT = 131072};

// Column-major shader constants in common/per_view.hlsli.
RN_ENUM(rn_world_view_flags){
    RN_WORLD_VIEW_SKY = 1,
    RN_WORLD_VIEW_OIT = 2,
    RN_WORLD_VIEW_WATER = 4,
    RN_WORLD_VIEW_OUTLINE = 8,
    RN_WORLD_VIEW_GIZMO_DEPTH = 16,
    RN_WORLD_VIEW_CLOUDS = 32,
    RN_WORLD_VIEW_WIREFRAME = 64};

RN_ENUM(rn_world_frame_flags){
    RN_WORLD_CLEAR = 1,
    RN_WORLD_SKY = 2,
    RN_WORLD_MAIN = 4};

RN_ENUM(rn_world_attachment){
    RN_WORLD_DEPTH_BOUNDS,
    RN_WORLD_DEPTH_BOUNDS_CULLED,
    RN_WORLD_TRANSMITTANCE_0,
    RN_WORLD_TRANSMITTANCE_1,
    RN_WORLD_ACCUMULATION,
    RN_WORLD_CLOUD_DEPTH,
    RN_WORLD_WATER_DEPTH,
    RN_WORLD_GIZMO_DEPTH,
    RN_WORLD_ENTITY_OUTLINE,
    RN_WORLD_ATTACHMENT_COUNT};

RN_ENUM(rn_world_instance_domain){
    RN_WORLD_ENTITY,
    RN_WORLD_PARTICLE,
    RN_WORLD_SHADOW};

RN_ENUM(rn_world_item_kind){
    RN_WORLD_DYNAMIC_DRAW,
    RN_WORLD_INSTANCE_BATCH};

RN_ENUM(rn_world_draw_origin){
    RN_WORLD_ORIGIN_NATIVE,
    RN_WORLD_ORIGIN_VANILLA,
    RN_WORLD_ORIGIN_OVERRIDDEN_VANILLA,
    RN_WORLD_ORIGIN_CUSTOM};

RN_ENUM(rn_batch_flags){
    RN_BATCH_MEASURE = 1,
    RN_BATCH_BORROW_POOLED = 2};

RN_ENUM(rn_submit_flags){
    RN_SUBMIT_FLAG_DEVICE_LOST = 1u,
    RN_SUBMIT_FLAG_TERMINAL_ERROR = 2u};

RN_ENUM(rn_telemetry_flags){
    RN_TELEMETRY_HAS_GPU_NS = 1,
    RN_TELEMETRY_HAS_DRIVER_LATENCY = 2};

typedef struct rn_runtime rn_runtime;
typedef struct rn_renderer rn_renderer;
typedef struct rn_texture rn_texture;
typedef struct rn_buffer rn_buffer;
typedef struct rn_pipeline rn_pipeline;
typedef struct rn_query_pool rn_query_pool;

// Strings are UTF-8, zero-terminated and stored inline; no allocation crosses this ABI.
typedef struct rn_abi_info {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t pointer_size;
    uint32_t flags;  // bit 0: dirty RadRay; bit 1: static CRT; bit 2: mimalloc enabled.
    char build_id[72];
    char radray_commit[48];
    char configuration[16];
    char platform[24];
    char toolchain[64];
} rn_abi_info;

typedef struct rn_env_desc {
    uint32_t struct_size;
    rn_backend backend;
    rn_env_flags flags;
    // Borrowed absolute UTF-8 path to the shader worker; DXC resides in its directory.
    const char* compiler_worker_path;
} rn_env_desc;

RN_ENUM(rn_surface_type){
    RN_SURFACE_NONE = 0,
    RN_SURFACE_WIN32 = 1,
    RN_SURFACE_WAYLAND = 3,
    RN_SURFACE_XLIB = 4};

typedef struct rn_surface_handle {
    rn_surface_type surface_type;
    uint32_t reserved;
    uint64_t display, window;
} rn_surface_handle;

RN_ENUM(rn_surface_state_flags){
    RN_SURFACE_STATE_VISIBLE = 1u,
    RN_SURFACE_STATE_VSYNC = 2u,
    RN_SURFACE_STATE_ALLOW_TEARING = 4u,
    RN_SURFACE_STATE_RECREATE = 8u,
    RN_SURFACE_STATE_HIDDEN = 16u,
    RN_SURFACE_STATE_LOW_LATENCY = 32u,
    RN_SURFACE_STATE_DISABLE_PACING = 64u,
    RN_SURFACE_STATE_REFLEX = 128u,
    RN_SURFACE_STATE_REFLEX_BOOST = 256u};

RN_ENUM(rn_latency_marker){
    RN_LATENCY_SIMULATION_START, RN_LATENCY_SIMULATION_END, RN_LATENCY_RENDER_SUBMIT_START, RN_LATENCY_RENDER_SUBMIT_END,
    RN_LATENCY_PRESENT_START, RN_LATENCY_PRESENT_END, RN_LATENCY_INPUT_SAMPLE, RN_LATENCY_TRIGGER_FLASH};

RN_ENUM(rn_pacing_flags){RN_PACING_REFLEX_SLEPT = 1u};

typedef struct rn_pacing_result {
    uint64_t frame_id;
    uint32_t flags, reserved;
} rn_pacing_result;

typedef struct rn_surface_state {
    uint32_t width, height, flags, back_buffer_count;  // 0 selects the RadRay default; manual values are 2 and 3.
    uint32_t minimum_interval_us;
} rn_surface_state;

typedef struct rn_runtime_desc {
    uint32_t struct_size, reserved;
    rn_surface_handle compatible_surface;
} rn_runtime_desc;

typedef struct rn_device_info {
    uint32_t struct_size;
    rn_backend backend;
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
} rn_device_info;

// Pack bytes are borrowed only during rn_create_renderer; no pointer is retained.
typedef struct rn_renderer_desc {
    uint32_t struct_size, flags;
    const void* shader_pack;
    uint64_t shader_pack_size;
} rn_renderer_desc;

typedef struct rn_shader_source {
    const char* logical_name;
    const uint8_t* data;
    uint64_t size;
} rn_shader_source;

typedef struct rn_shader_pack_compile_desc {
    uint32_t struct_size;
    uint32_t source_count;
    const char* descriptor_json;
    const rn_shader_source* sources;
    const char* const* include_dirs;
    uint32_t include_count;
    uint32_t reserved;
    const char* output_path;  // Caller-owned temporary file, published after success.
} rn_shader_pack_compile_desc;

typedef struct rn_shader_pack_bytes {
    const void* data;
    uint64_t size;
} rn_shader_pack_bytes;

typedef struct rn_pipeline_desc {
    uint32_t struct_size, word_count;
    const char* program;
    const uint32_t* words;
    /* When material and both pack fields are zero, resolve program from the immutable default pack. */
    const void* shader_pack;
    uint64_t shader_pack_size;
    uint64_t material;
    const char* light_mode;
    const char* variant;
    uint64_t keyword_mask;
    rn_pipeline* world_source;
} rn_pipeline_desc;

typedef struct rn_texture_desc {
    uint32_t struct_size, width, height, mip_levels;
    rn_pixel_format format;
    uint32_t array_layers, flags, reserved;
} rn_texture_desc;

typedef struct rn_texture_upload_desc {
    uint32_t struct_size, mip_level;
    rn_texture* texture;
    uint32_t x, y, width, height, row_pitch, array_layer;
    const void* pixels;
    uint64_t byte_size;
} rn_texture_upload_desc;

typedef struct rn_texture_sampling {
    uint32_t base_mip, mip_count;
    float max_lod;
    uint32_t max_anisotropy;
} rn_texture_sampling;

typedef struct rn_buffer_desc {
    uint32_t struct_size, usage;
    uint64_t size;
    const void* initial;
} rn_buffer_desc;

typedef struct rn_buffer_result {
    rn_buffer* buffer;
    void* mapped;
} rn_buffer_result;

typedef struct rn_mapped_range {
    rn_buffer* buffer;
    uint64_t offset, length;
} rn_mapped_range;

typedef struct rn_terrain_mesh_layout {
    uint32_t group_quad_counts[7];
    uint32_t flags;
    float minimum[3];
    float maximum[3];
    const uint8_t* original_quad_groups;
    uint32_t original_quad_groups_bytes;
    uint32_t reserved;
} rn_terrain_mesh_layout;

typedef struct rn_mesh_update {
    uint64_t id;
    const void* vertices;
    uint32_t vertex_count;
    rn_material_mode layer;
    const rn_terrain_mesh_layout* layout;
} rn_mesh_update;

typedef struct rn_index_update {
    uint64_t mesh_id;
    const void* indices;
    uint32_t count, index_stride;  // 0 and 4 select 32-bit, 2 selects 16-bit.
} rn_index_update;

typedef struct rn_instance {
    int32_t origin[3];
    uint32_t fade_start_ms;
} rn_instance;

// UINT32_MAX requests all groups; explicit masks intersect native conservative face culling.
typedef struct rn_visible_item {
    uint64_t mesh;
    uint32_t element_mask, sort_key, first_instance, instance_count;
} rn_visible_item;

// With RN_FRAME_TERRAIN_VISIBLE_IDS the visible array is followed by one ID pair per item. UINT32_MAX first_instance marks a section with no current MC draw.
typedef struct rn_terrain_draw_ids {
    uint32_t base_vertex, first_instance;
} rn_terrain_draw_ids;

typedef struct rn_terrain_view_desc {
    uint32_t struct_size, flags;
    uint64_t epoch, output_sequence;
    const rn_index_update* indices;
    const rn_mesh_update* meshes;
    const uint64_t* removed_meshes;
    const rn_visible_item* visible;
    const rn_instance* instances;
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
} rn_terrain_view_desc;

typedef struct rn_world_state {
    float projection[16], view_rotation[16], inverse_view_rotation[16];
    int32_t camera_block[3];
    uint32_t flags;
    float camera_fraction[3], partial_tick;
    float fog_color[4], fog_distances[4], clear_color[4], sky_angles[4], weather[4], relative_border[4];
    uint32_t cloud_color, border_tint, cloud_range, weather_radius;
    float sky_color_flash[4];
} rn_world_state;

typedef struct rn_world_rect {
    int32_t x, y;
    uint32_t width, height;
} rn_world_rect;

typedef struct rn_world_target {
    rn_texture* texture;
    uint32_t mip, layer;
} rn_world_target;

typedef struct rn_world_binding {
    uint64_t resource, offset, size;
    uint8_t kind, format;
    uint16_t slot;
    uint32_t routing;
    rn_texture_sampling sampling;
} rn_world_binding;

typedef struct rn_world_bindings {
    const rn_world_binding* entries;
    const uint8_t* push;
    uint32_t count, push_bytes;
} rn_world_bindings;

typedef struct rn_world_dynamic_draw {
    rn_pipeline* pipeline;
    rn_world_bindings bindings;
    rn_world_rect scissor;
    uint32_t kind, count, instances, first, first_instance;
    int32_t base_vertex;
} rn_world_dynamic_draw;

typedef struct rn_world_mesh_run {
    int32_t mesh_id;
    uint32_t first_instance, instance_count, reserved;
} rn_world_mesh_run;

typedef struct rn_world_instance_batch {
    rn_pipeline* pipeline;
    rn_world_bindings bindings;
    rn_world_rect scissor;
    const rn_world_mesh_run* runs;
    uint64_t upload_offset;
    uint32_t run_count, instance_count, instance_stride;
    rn_world_instance_domain domain;
    uint32_t oit_stage_mask, reserved;
} rn_world_instance_batch;

// The order of entries within one queue is the order in which they were collected.
typedef struct rn_ordered_world_item {
    rn_world_item_kind kind;
    uint32_t index, queue;
    rn_world_draw_origin origin;
} rn_ordered_world_item;

typedef struct rn_world_terrain_sampler {
    rn_texture* texture;
    rn_texture_sampling sampling;
    uint32_t sampler_flags, reserved;
} rn_world_terrain_sampler;

// Indexed by terrain stage (solid, cutout, translucent and the three OIT stages).
typedef struct rn_world_terrain_override {
    rn_pipeline* pipeline;
    rn_world_bindings bindings;
} rn_world_terrain_override;

typedef struct rn_world_terrain {
    rn_world_terrain_sampler atlas, light;
    rn_world_terrain_override stages[6];
    uint32_t view_index, stage_mask;
    rn_world_rect scissor;
} rn_world_terrain;

typedef struct rn_world_helper_pass {
    rn_pipeline* pipeline;
    rn_world_bindings bindings;
} rn_world_helper_pass;

typedef struct rn_world_helpers {
#ifdef __cplusplus
    using Pass = rn_world_helper_pass;
#endif
    rn_world_helper_pass blit_depth;
    rn_world_helper_pass blit_depth_during_depth_bounds;
    rn_world_helper_pass blit_depth_bounds;
    rn_world_helper_pass oit_depth_bounds_cull;
    rn_world_helper_pass oit_composite;
    rn_world_helper_pass integrate_depth;
} rn_world_helpers;

typedef struct rn_world_frame_desc {
    uint32_t struct_size, flags;
    rn_world_rect area;
    rn_world_target color, depth;
    rn_world_target attachments[RN_WORLD_ATTACHMENT_COUNT];
    rn_world_helpers helpers;
    const rn_world_state* view;
    const rn_world_terrain* terrain;
    const rn_world_dynamic_draw* draws;
    const rn_world_instance_batch* instances;
    const rn_ordered_world_item* items;
    uint32_t draw_count, instance_count, item_count, reserved;
} rn_world_frame_desc;

typedef struct rn_timestamp_write {
    rn_query_pool* pool;
    uint32_t slot, reserved;
} rn_timestamp_write;

typedef struct rn_query_sample {
    uint64_t sequence, ticks;
} rn_query_sample;  // Zero sequence denotes an unavailable slot.

typedef struct rn_batch_desc {
    uint32_t struct_size, flags;
    rn_surface_state surface;
    const void* commands;
    uint64_t command_bytes;
    const void* uploads;
    uint64_t upload_bytes;
    const void* instance_uploads;
    uint64_t instance_upload_bytes;
    const rn_mapped_range* dirty_ranges;
    uint32_t dirty_count, reserved;
    const rn_terrain_view_desc* views;
    uint32_t view_count, view_reserved;
    const rn_timestamp_write* queries;
    uint32_t query_count, query_reserved;
    const rn_world_frame_desc* worlds;
    uint32_t world_count, world_reserved;
    uint64_t host_submit_ns;  // Optional host monotonic timestamp at entry, for measured batches.
    uint64_t latency_frame_id;  // Input frame associated with the presentation batch, zero if absent.
} rn_batch_desc;

typedef struct rn_wait_result {
    uint64_t consumed_sequence, submitted_sequence, completed_sequence, presented_frames;
    uint32_t flags, reserved;
} rn_wait_result;

typedef struct rn_submit_result {
    uint64_t sequence;
    rn_wait_result progress;
} rn_submit_result;

// Opt-in measurement: completed GPU sequence/time, current wait/prepare/RDG/present wall times, all nanoseconds.
typedef struct rn_frame_metrics {
    uint64_t terrain_upload_bytes, texture_upload_bytes, scene_upload_bytes;
    uint64_t terrain_records, terrain_calls, scene_calls, bind_calls;
    uint64_t vertex_capacity, index_capacity, geometry_allocated;
    uint64_t slot_index, linear_initial_bytes, linear_overflow_calls, linear_overflow_bytes, scratch_growth_calls, scratch_growth_bytes;
    uint64_t staging_used, staging_capacity, dynamic_used, dynamic_capacity;
} rn_frame_metrics;

typedef struct rn_batch_telemetry {
    uint64_t sequence;
    uint32_t flags, reserved;
    uint64_t gpu_ns, wait_ns, prepare_ns, rdg_ns, present_ns;
    rn_frame_metrics metrics;
    uint64_t host_present_start_ns;  // Successful Present call entry on the host clock, or zero.
    uint64_t driver_render_queue_ns, driver_pc_latency_ns;
} rn_batch_telemetry;


#ifdef __cplusplus
extern "C" {
#endif

RAYNIUM_API uint32_t rn_get_abi_version(void) RN_NOEXCEPT;

// Status-returning calls return only OK/FAILED; failures are logged where detected.
// Internal invariant violations and unexpected C++ exceptions log and abort.
// Query failure leaves info unchanged.
RAYNIUM_API rn_status rn_query_abi(rn_abi_info* info, uint32_t capacity) RN_NOEXCEPT;

// One environment per loaded library. Duplicate initialization fails without changing it.
// Creates no GPU device. D3D12 validation requires initialization before host graphics.
// All lifecycle calls are serialized on the environment's initializing thread.
RAYNIUM_API rn_status rn_init_env(const rn_env_desc* desc) RN_NOEXCEPT;

// Fails and preserves the environment while a runtime is live. Uninitialized is OK.
// Success releases the factory/instance, but does not disable the D3D12 debug layer.
// Destroy the environment before unloading this library.
RAYNIUM_API rn_status rn_destroy_env(void) RN_NOEXCEPT;

// Requires an initialized environment; at most one runtime may be active.
// Creation failure preserves the environment; runtime destruction allows recreation.
// Inputs are borrowed only for this call; buffers must not overlap. struct_size must
// equal sizeof(rn_runtime_desc). A valid out_runtime is set to NULL on failure.
// No exception may cross this boundary.
RAYNIUM_API rn_status rn_create_runtime(const rn_runtime_desc* desc, rn_runtime** out_runtime) RN_NOEXCEPT;

// Query failure leaves info unchanged. The buffer capacity is in bytes.
RAYNIUM_API rn_status rn_query_device_info(rn_runtime*, rn_device_info*, uint32_t) RN_NOEXCEPT;

// NULL is a no-op. A live pointer must be destroyed exactly once, before library unload.
// All renderers must already have been successfully destroyed.
// Wrong owner/thread or a live renderer logs and aborts.
RAYNIUM_API rn_status rn_destroy_runtime(rn_runtime* runtime) RN_NOEXCEPT;

// Calls are serialized on the runtime owner thread. Failed creation clears the output handle.
RAYNIUM_API rn_status rn_create_renderer(rn_runtime*, const rn_renderer_desc*, rn_renderer**) RN_NOEXCEPT;

// Tag IDs are case-sensitive, nonzero, and local to one renderer. Reloading packs preserves the table.
RAYNIUM_API rn_status rn_set_active_world_renderer(rn_renderer*, const char* id) RN_NOEXCEPT;

RAYNIUM_API rn_status rn_destroy_renderer(rn_renderer*) RN_NOEXCEPT;

// The host keeps the window and display alive until synchronous detach returns.
RAYNIUM_API rn_status rn_attach_surface(rn_renderer*, const rn_surface_handle*) RN_NOEXCEPT;
RAYNIUM_API rn_status rn_detach_surface(rn_renderer*) RN_NOEXCEPT;

RAYNIUM_API rn_status rn_compile_shader_pack(const rn_shader_pack_compile_desc* desc) RN_NOEXCEPT;

// Replaces the renderer extension set at its next batch boundary. Input bytes are borrowed for this call.
RAYNIUM_API rn_status rn_replace_shader_packs(rn_renderer*, const rn_shader_pack_bytes*, uint32_t count) RN_NOEXCEPT;

// A material selects the currently staged definition. Release it after all tape references have been consumed.
RAYNIUM_API rn_status rn_register_material(rn_renderer*, const char* shader_id, uint64_t* handle) RN_NOEXCEPT;

RAYNIUM_API rn_status rn_destroy_material(rn_renderer*, uint64_t handle) RN_NOEXCEPT;

RAYNIUM_API rn_status rn_register_pipeline(rn_renderer*, const rn_pipeline_desc*, rn_pipeline**) RN_NOEXCEPT;

RAYNIUM_API rn_status rn_destroy_pipeline(rn_renderer*, rn_pipeline*) RN_NOEXCEPT;

// Resource handles belong to the creating renderer. Keep resources referenced by commands alive until consumed.
RAYNIUM_API rn_status rn_create_texture(rn_renderer*, const rn_texture_desc*, rn_texture**) RN_NOEXCEPT;

RAYNIUM_API rn_status rn_upload_texture(rn_renderer*, const rn_texture_upload_desc*) RN_NOEXCEPT;

RAYNIUM_API rn_status rn_destroy_texture(rn_renderer*, rn_texture* texture) RN_NOEXCEPT;

RAYNIUM_API rn_status rn_create_buffer(rn_renderer*, const rn_buffer_desc*, rn_buffer_result*) RN_NOEXCEPT;
RAYNIUM_API rn_status rn_destroy_buffer(rn_renderer*, rn_buffer* buffer) RN_NOEXCEPT;

// User mesh IDs start at 16. Vertex bytes are copied during the call (24 B/vertex, quad-indexed).
RAYNIUM_API rn_status rn_upsert_model_mesh(rn_renderer*, int32_t mesh_id, const void* vertex_data, uint32_t vertex_bytes, uint32_t vertex_count, uint32_t index_count, uint32_t* out_page_id) RN_NOEXCEPT;

RAYNIUM_API rn_status rn_remove_model_mesh(rn_renderer*, int32_t mesh_id) RN_NOEXCEPT;

RAYNIUM_API rn_status rn_create_query_pool(rn_renderer*, uint32_t count, rn_query_pool** pool) RN_NOEXCEPT;
RAYNIUM_API rn_status rn_sync_query_pool(rn_renderer*, rn_query_pool* pool, uint32_t first, uint32_t count, rn_query_sample*, rn_wait_result*) RN_NOEXCEPT;
RAYNIUM_API rn_status rn_destroy_query_pool(rn_renderer*, rn_query_pool* pool) RN_NOEXCEPT;

// Command records are eight-byte aligned. Dirty ranges are consumed during the call.
// With RN_BATCH_BORROW_POOLED all other descriptor tables and payloads are borrowed
// read-only until consumed_sequence reaches the packet sequence. Otherwise they are copied.
RAYNIUM_API rn_status rn_submit_frame(rn_renderer*, const rn_batch_desc*, rn_submit_result*) RN_NOEXCEPT;

RAYNIUM_API rn_status rn_wait_submit(rn_renderer*, uint64_t sequence, int64_t timeout_ns, rn_wait_result* result) RN_NOEXCEPT;

RAYNIUM_API rn_status rn_flush_renderer(rn_renderer*, rn_wait_result*) RN_NOEXCEPT;

RAYNIUM_API rn_status rn_drain_telemetry(rn_renderer*, rn_batch_telemetry*, uint32_t capacity, uint32_t* out_count) RN_NOEXCEPT;

RAYNIUM_API rn_status rn_wait_pacing(rn_renderer*, const rn_surface_state*, uint64_t timeout_ns, rn_pacing_result*) RN_NOEXCEPT;
RAYNIUM_API rn_status rn_mark_latency(rn_renderer*, uint64_t frame_id, rn_latency_marker marker) RN_NOEXCEPT;
#ifdef __cplusplus
}
#endif
#undef RN_ENUM
#undef RN_NOEXCEPT
