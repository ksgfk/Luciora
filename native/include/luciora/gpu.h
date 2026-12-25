#pragma once

#include <stdint.h>
#include <stddef.h>
#include <luciora/platform.h>
#include <luciora/bridge.h>

#define LUCIORA_GPU_ABI_VERSION 81u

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
    const char* cache_dir;  // Optional UTF-8 path borrowed during create_runtime; NULL disables disk cache.
} luciora_gpu_runtime_desc;

typedef struct luciora_gpu_device_info {
    uint32_t struct_size;
    luciora_gpu_backend backend;
    uint32_t device_type, vendor_id;  // 0 unknown, 1 integrated, 2 discrete, 3 software.
    uint64_t uniform_offset_alignment;
    uint32_t max_texture_size, max_color_attachments;
    float max_anisotropy;
    uint32_t flags;  // luciora_gpu_device_features
    char name[256], vendor[64], driver[128];
    uint64_t max_buffer_size, max_uniform_buffer_range, max_storage_buffer_range;
    uint64_t storage_offset_alignment, texel_offset_alignment, buffer_copy_offset_alignment, texture_placement_alignment;
    uint32_t texture_pitch_alignment, max_texture_1d, max_texture_3d, max_array_layers;
    uint32_t max_vertex_bindings, max_push_constant_bytes, max_draw_indirect_count, timestamp_valid_bits;
    uint64_t timestamp_frequency;
    double timestamp_period_ns;
    uint64_t host_coherent_atom_size;
} luciora_gpu_device_info;

typedef struct luciora_gpu_renderer_desc {
    uint32_t struct_size, flags;
} luciora_gpu_renderer_desc;

// All input ranges are borrowed. Each pair is VS, PS and optional Vulkan pixel-local PS.
typedef struct luciora_gpu_program_bytes {
    const void* data;
    uint64_t size;
} luciora_gpu_program_bytes;

typedef struct luciora_gpu_program_desc {
    uint32_t struct_size;
    luciora_gpu_backend backend;
    const char* shader_id;
    const luciora_gpu_program_bytes* stages;
    uint32_t pair_count;
    uint32_t reserved;
    // On success the caller owns this allocation until luciora_gpu_release_program.
    luciora_gpu_program_bytes output;
} luciora_gpu_program_desc;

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
    /* External GLSL LPC8 pack bytes; required for every registered pipeline. */
    const void* program_data;
    uint64_t program_size;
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
    uint64_t reserved_before_queries[2];  // Must be zero.
    const luciora_gpu_timestamp_write* queries;
    uint32_t query_count, query_reserved;
    uint64_t reserved_after_queries[2];  // Must be zero.
    uint64_t host_submit_ns;             // Optional host monotonic timestamp at entry, for measured batches.
    uint64_t latency_frame_id;           // Input frame associated with the presentation batch, zero if absent.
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
    uint64_t translucent_indices, translucent_records, translucent_calls;  // NOLINT(readability-identifier-naming) C ABI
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

LUCIORA_GPU_API uint32_t luciora_gpu_get_abi_version(void) LUCIORA_GPU_NOEXCEPT;

// Status-returning calls return only OK/FAILED; failures are logged where detected.
// Internal invariant violations and unexpected C++ exceptions log and abort.
// Query failure leaves info unchanged.
LUCIORA_GPU_API luciora_status luciora_gpu_query_abi(luciora_gpu_abi_info* info, uint32_t capacity) LUCIORA_GPU_NOEXCEPT;

// One environment per loaded library. Duplicate initialization fails without changing it.
// Creates no GPU device. D3D12 validation requires initialization before host graphics.
// All lifecycle calls are serialized on the environment's initializing thread.
LUCIORA_GPU_API luciora_status luciora_gpu_init_env(const luciora_gpu_env_desc* desc) LUCIORA_GPU_NOEXCEPT;

// Fails and preserves the environment while a runtime is live. Uninitialized is OK.
// Success releases the factory/instance, but does not disable the D3D12 debug layer.
// Destroy the environment before unloading this library.
LUCIORA_GPU_API luciora_status luciora_gpu_destroy_env(void) LUCIORA_GPU_NOEXCEPT;

// Requires an initialized environment; at most one runtime may be active.
// Creation failure preserves the environment; runtime destruction allows recreation.
// Inputs are borrowed only for this call; buffers must not overlap. struct_size must
// equal sizeof(luciora_gpu_runtime_desc). A valid out_runtime is set to NULL on failure.
// No exception may cross this boundary.
LUCIORA_GPU_API luciora_status luciora_gpu_create_runtime(const luciora_gpu_runtime_desc* desc, luciora_gpu_runtime** out_runtime) LUCIORA_GPU_NOEXCEPT;

// Query failure leaves info unchanged. The buffer capacity is in bytes.
LUCIORA_GPU_API luciora_status luciora_gpu_query_device_info(luciora_gpu_runtime*, luciora_gpu_device_info*, uint32_t) LUCIORA_GPU_NOEXCEPT;

// NULL is a no-op. A live pointer must be destroyed exactly once, before library unload.
// All renderers must already have been successfully destroyed.
// Wrong owner/thread or a live renderer returns LUCIORA_STATUS_FAILED without destroying it.
LUCIORA_GPU_API luciora_status luciora_gpu_destroy_runtime(luciora_gpu_runtime* runtime) LUCIORA_GPU_NOEXCEPT;

// Calls are serialized on the runtime owner thread. Failed creation clears the output handle.
LUCIORA_GPU_API luciora_status luciora_gpu_create_renderer(luciora_gpu_runtime*, const luciora_gpu_renderer_desc*, luciora_gpu_renderer**) LUCIORA_GPU_NOEXCEPT;

// Tag IDs are case-sensitive, nonzero, and local to one renderer. Reloading packs preserves the table.
LUCIORA_GPU_API luciora_status luciora_gpu_set_hdr_config(luciora_gpu_renderer*, const luciora_gpu_hdr_config*) LUCIORA_GPU_NOEXCEPT;
LUCIORA_GPU_API luciora_status luciora_gpu_get_display_status(luciora_gpu_renderer*, luciora_gpu_display_status*) LUCIORA_GPU_NOEXCEPT;
#define LUCIORA_GPU_CANVAS_LDR 0u
#define LUCIORA_GPU_CANVAS_LINEAR_REACTIVE 1u
#define LUCIORA_GPU_TRANSPARENCY_PASSTHROUGH 0u
#define LUCIORA_GPU_TRANSPARENCY_VANILLA_ORDERED 1u
#define LUCIORA_GPU_TRANSPARENCY_PHYSICAL 2u

LUCIORA_GPU_ENUM(luciora_gpu_extraction_flags){
    LUCIORA_GPU_EXTRACT_NONE = 0u,
    LUCIORA_GPU_EXTRACT_MATERIALS = 1u << 0u,
    LUCIORA_GPU_EXTRACT_PURE_VOXEL_AO = 1u << 1u,
    LUCIORA_GPU_EXTRACT_PBR_ATLASES = 1u << 2u,
    LUCIORA_GPU_EXTRACT_MATERIAL_LUT = 1u << 3u,
    LUCIORA_GPU_EXTRACT_ENVIRONMENT = 1u << 4u,
    LUCIORA_GPU_EXTRACT_TEMPORAL_HISTORY = 1u << 5u,
    LUCIORA_GPU_EXTRACT_RESIDENT_360 = 1u << 6u};

LUCIORA_GPU_ENUM(luciora_gpu_terrain_layout){
    LUCIORA_GPU_TERRAIN_LAYOUT_NATIVE_RAW = 0u,
    LUCIORA_GPU_TERRAIN_LAYOUT_VANILLA_SLIM = 1u,
    LUCIORA_GPU_TERRAIN_LAYOUT_MODERN_CLUSTER_SOA = 2u};

typedef struct luciora_gpu_extraction_profile {
    uint32_t struct_size;
    uint32_t canvas_mode;
    uint32_t transparency_model;
    luciora_gpu_terrain_layout terrain_layout;
    uint32_t preferred_streams;
    uint32_t required_capabilities;
    uint32_t quad_stride_bytes;
    uint32_t reserved;
} luciora_gpu_extraction_profile;

typedef struct luciora_gpu_world_renderer_info {
    uint32_t struct_size;
    uint32_t reserved;
    char id[64];
    luciora_gpu_extraction_profile profile;
} luciora_gpu_world_renderer_info;

/* Lists all registered C++ world renderers. If entries is NULL and capacity is 0, writes total count to out_count. */
LUCIORA_GPU_API luciora_status luciora_gpu_list_world_renderers(
    luciora_gpu_world_renderer_info* entries,
    uint32_t capacity,
    uint32_t* out_count) LUCIORA_GPU_NOEXCEPT;

/* Locks the single session-wide world renderer on startup. Must be called before luciora_gpu_submit_frame;
   a second call fails without modifying state. */
LUCIORA_GPU_API luciora_status luciora_gpu_lock_world_renderer(
    luciora_gpu_renderer* renderer,
    const char* id,
    luciora_gpu_extraction_profile* out_profile) LUCIORA_GPU_NOEXCEPT;

/* Replaces the locked renderer's configuration atomically. An empty JSON object restores defaults. */
LUCIORA_GPU_API luciora_status luciora_gpu_configure_world_renderer(luciora_gpu_renderer*, const char* id, const char* json_utf8) LUCIORA_GPU_NOEXCEPT;

LUCIORA_GPU_ENUM(luciora_gpu_pack_flags){
    LUCIORA_GPU_PACK_NONE = 0u,
    LUCIORA_GPU_PACK_EXTENDED_COLOR = 1u << 0u};

typedef struct luciora_gpu_pack_terrain_result {
    uint32_t struct_size;
    uint32_t format;  // luciora_terrain_format
    uint64_t packed_bytes;
    float bounds[6];
    luciora_quad_range buckets[LUCIORA_BUCKET_COUNT];
} luciora_gpu_pack_terrain_result;

/* Pure thread-safe helper: computes exact output byte size for packing one vanilla terrain layer. */
LUCIORA_GPU_API luciora_status luciora_gpu_measure_terrain_layer(
    luciora_gpu_terrain_layout layout,
    luciora_terrain_layer layer,
    uint64_t src_bytes,
    uint32_t face_count,
    uint64_t* out_packed_bytes) LUCIORA_GPU_NOEXCEPT;

/* Pure thread-safe helper: computes AABB, partitions SOLID/CUTOUT into 7 directional buckets,
   preserves TRANSLUCENT 0..N-1 quad indices, and encodes directly into dst in a single pass. */
LUCIORA_GPU_API luciora_status luciora_gpu_pack_terrain_layer(
    luciora_gpu_terrain_layout layout,
    luciora_terrain_layer layer,
    uint32_t pack_flags,
    const void* src_data,
    uint64_t src_bytes,
    uint32_t face_count,
    void* dst_data,
    uint64_t dst_capacity,
    luciora_gpu_pack_terrain_result* out_result) LUCIORA_GPU_NOEXCEPT;

LUCIORA_GPU_API luciora_status luciora_gpu_destroy_renderer(luciora_gpu_renderer*) LUCIORA_GPU_NOEXCEPT;

// The host keeps the window and display alive until synchronous detach returns.
LUCIORA_GPU_API luciora_status luciora_gpu_attach_surface(luciora_gpu_renderer*, const luciora_gpu_surface_handle*) LUCIORA_GPU_NOEXCEPT;
LUCIORA_GPU_API luciora_status luciora_gpu_detach_surface(luciora_gpu_renderer*) LUCIORA_GPU_NOEXCEPT;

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
    const void* program_data;
    uint64_t program_size;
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
    // Byte offset into program_data and word count of the paired SPIR-V fragment, both zero if absent.
    uint32_t pixel_local_offset, pixel_local_word_count;
} luciora_gpu_shader_interface_query;

// Interface string pointers borrow the caller's names buffer until it is released.
LUCIORA_GPU_API luciora_status luciora_gpu_query_shader_interface(luciora_gpu_shader_interface_query* query) LUCIORA_GPU_NOEXCEPT;

LUCIORA_GPU_API luciora_status luciora_gpu_compile_program(luciora_gpu_program_desc* desc) LUCIORA_GPU_NOEXCEPT;
LUCIORA_GPU_API void luciora_gpu_release_program(luciora_gpu_program_bytes* output) LUCIORA_GPU_NOEXCEPT;

LUCIORA_GPU_API luciora_status luciora_gpu_create_pass_layout(luciora_gpu_renderer*, const luciora_gpu_pass_layout_desc*, luciora_gpu_pass_layout**) LUCIORA_GPU_NOEXCEPT;
LUCIORA_GPU_API luciora_status luciora_gpu_destroy_pass_layout(luciora_gpu_renderer*, luciora_gpu_pass_layout*) LUCIORA_GPU_NOEXCEPT;

LUCIORA_GPU_API luciora_status luciora_gpu_register_pipeline(luciora_gpu_renderer*, const luciora_gpu_pipeline_desc*, luciora_gpu_pipeline**) LUCIORA_GPU_NOEXCEPT;

LUCIORA_GPU_API luciora_status luciora_gpu_destroy_pipeline(luciora_gpu_renderer*, luciora_gpu_pipeline*) LUCIORA_GPU_NOEXCEPT;

// Resource handles belong to the creating renderer. Keep resources referenced by commands alive until consumed.
LUCIORA_GPU_API luciora_status luciora_gpu_create_texture(luciora_gpu_renderer*, const luciora_gpu_texture_desc*, luciora_gpu_texture**) LUCIORA_GPU_NOEXCEPT;

LUCIORA_GPU_API luciora_status luciora_gpu_upload_texture(luciora_gpu_renderer*, const luciora_gpu_texture_upload_desc*) LUCIORA_GPU_NOEXCEPT;

LUCIORA_GPU_API luciora_status luciora_gpu_destroy_texture(luciora_gpu_renderer*, luciora_gpu_texture* texture) LUCIORA_GPU_NOEXCEPT;

LUCIORA_GPU_API luciora_status luciora_gpu_create_buffer(luciora_gpu_renderer*, const luciora_gpu_buffer_desc*, luciora_gpu_buffer_result*) LUCIORA_GPU_NOEXCEPT;
LUCIORA_GPU_API luciora_status luciora_gpu_destroy_buffer(luciora_gpu_renderer*, luciora_gpu_buffer* buffer) LUCIORA_GPU_NOEXCEPT;

// User mesh IDs start at 16. Vertex bytes are copied during the call (24 B/vertex, quad-indexed).
LUCIORA_GPU_API luciora_status luciora_gpu_upsert_model_mesh(luciora_gpu_renderer*, int32_t mesh_id, const void* vertex_data, uint32_t vertex_bytes, uint32_t vertex_count, uint32_t index_count, uint32_t* out_page_id) LUCIORA_GPU_NOEXCEPT;

LUCIORA_GPU_API luciora_status luciora_gpu_remove_model_mesh(luciora_gpu_renderer*, int32_t mesh_id) LUCIORA_GPU_NOEXCEPT;

LUCIORA_GPU_API luciora_status luciora_gpu_create_query_pool(luciora_gpu_renderer*, uint32_t count, luciora_gpu_query_pool** pool) LUCIORA_GPU_NOEXCEPT;
LUCIORA_GPU_API luciora_status luciora_gpu_sync_query_pool(luciora_gpu_renderer*, luciora_gpu_query_pool* pool, uint32_t first, uint32_t count, luciora_gpu_query_sample*, luciora_gpu_wait_result*) LUCIORA_GPU_NOEXCEPT;
LUCIORA_GPU_API luciora_status luciora_gpu_destroy_query_pool(luciora_gpu_renderer*, luciora_gpu_query_pool* pool) LUCIORA_GPU_NOEXCEPT;

// Command records are eight-byte aligned. Dirty ranges are consumed during the call.
// With LUCIORA_GPU_BATCH_BORROW_POOLED all other descriptor tables and payloads are borrowed
// read-only until consumed_sequence reaches the packet sequence. Otherwise they are copied.
LUCIORA_GPU_API luciora_status luciora_gpu_submit_frame(luciora_gpu_renderer*, const luciora_gpu_batch_desc*, luciora_gpu_submit_result*) LUCIORA_GPU_NOEXCEPT;

LUCIORA_GPU_API luciora_status luciora_gpu_wait_submit(luciora_gpu_renderer*, uint64_t sequence, int64_t timeout_ns, luciora_gpu_wait_result* result) LUCIORA_GPU_NOEXCEPT;

LUCIORA_GPU_API luciora_status luciora_gpu_flush_renderer(luciora_gpu_renderer*, luciora_gpu_wait_result*) LUCIORA_GPU_NOEXCEPT;

LUCIORA_GPU_API luciora_status luciora_gpu_drain_telemetry(luciora_gpu_renderer*, luciora_gpu_batch_telemetry*, uint32_t capacity, uint32_t* out_count) LUCIORA_GPU_NOEXCEPT;

LUCIORA_GPU_API luciora_status luciora_gpu_wait_pacing(luciora_gpu_renderer*, const luciora_gpu_surface_state*, uint64_t timeout_ns, luciora_gpu_pacing_result*) LUCIORA_GPU_NOEXCEPT;
LUCIORA_GPU_API luciora_status luciora_gpu_mark_latency(luciora_gpu_renderer*, uint64_t frame_id, luciora_gpu_latency_marker marker) LUCIORA_GPU_NOEXCEPT;
#ifdef __cplusplus
}
#endif
#undef LUCIORA_GPU_ENUM
#undef LUCIORA_GPU_NOEXCEPT
