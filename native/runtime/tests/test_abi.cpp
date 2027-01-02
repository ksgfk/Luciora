#include <luciora/atlas.h>
#include <luciora/ui.h>

#include <cstddef>

static_assert(sizeof(luciora_runtime_desc) == 16 && offsetof(luciora_runtime_desc, Flags) == 8 && offsetof(luciora_runtime_desc, Backend) == 12);
static_assert(luciora_runtime_desc{}.Backend == LUCIORA_BACKEND_VULKAN && LUCIORA_BACKEND_D3D12 == 1);
static_assert(sizeof(luciora_device_info) == 432 && offsetof(luciora_device_info, DriverVersion) == 256 &&
              offsetof(luciora_device_info, MaxBufferSize) == 384 && offsetof(luciora_device_info, DeviceLocalBytes) == 392 &&
              offsetof(luciora_device_info, VendorId) == 400 && offsetof(luciora_device_info, DeviceType) == 404 &&
              offsetof(luciora_device_info, MaxTextureSize) == 408 && offsetof(luciora_device_info, MinUniformOffsetAlignment) == 412 &&
              offsetof(luciora_device_info, MaxAnisotropy) == 416 && offsetof(luciora_device_info, MaxDrawIndirectCount) == 420 &&
              offsetof(luciora_device_info, LowLatencySupported) == 424 && offsetof(luciora_device_info, Reserved) == 428);
static_assert(sizeof(luciora_pacing_desc) == 24 && offsetof(luciora_pacing_desc, ReflexMode) == 8 &&
              offsetof(luciora_pacing_desc, MinimumIntervalUs) == 12 && offsetof(luciora_pacing_desc, Vsync) == 16 &&
              offsetof(luciora_pacing_desc, Reserved) == 20);
static_assert(sizeof(luciora_present_desc) == 32 && offsetof(luciora_present_desc, Height) == 4 && offsetof(luciora_present_desc, ClearColor) == 8 &&
              offsetof(luciora_present_desc, Flags) == 24 && offsetof(luciora_present_desc, Reserved) == 28);
static_assert(sizeof(luciora_present_result) == 8 && offsetof(luciora_present_result, ReflexFallback) == 4);
static_assert(sizeof(luciora_ui_vertex) == 24 && offsetof(luciora_ui_vertex, X) == 0 && offsetof(luciora_ui_vertex, Y) == 4 &&
              offsetof(luciora_ui_vertex, U) == 8 && offsetof(luciora_ui_vertex, V) == 12 && offsetof(luciora_ui_vertex, Color) == 16 && offsetof(luciora_ui_vertex, Pad) == 20);
static_assert(sizeof(luciora_ui_batch) == 40 && offsetof(luciora_ui_batch, Texture) == 0 && offsetof(luciora_ui_batch, ScissorX) == 8 &&
              offsetof(luciora_ui_batch, ScissorY) == 12 && offsetof(luciora_ui_batch, ScissorW) == 16 && offsetof(luciora_ui_batch, ScissorH) == 20 &&
              offsetof(luciora_ui_batch, FirstQuad) == 24 && offsetof(luciora_ui_batch, QuadCount) == 28 && offsetof(luciora_ui_batch, BlendMode) == 32 &&
              offsetof(luciora_ui_batch, Flags) == 36);
static_assert(sizeof(luciora_ui_frame_desc) == 48 && offsetof(luciora_ui_frame_desc, PanoramaTexture) == 0 && offsetof(luciora_ui_frame_desc, PanoramaSpinDegrees) == 8 &&
              offsetof(luciora_ui_frame_desc, BlurRadius) == 12 && offsetof(luciora_ui_frame_desc, BlurSplitBatch) == 16 && offsetof(luciora_ui_frame_desc, VertexCount) == 20 &&
              offsetof(luciora_ui_frame_desc, Vertices) == 24 && offsetof(luciora_ui_frame_desc, Batches) == 32 && offsetof(luciora_ui_frame_desc, BatchCount) == 40 &&
              offsetof(luciora_ui_frame_desc, Reserved) == 44);
static_assert(sizeof(luciora_texture_desc) == 24 && offsetof(luciora_texture_desc, Width) == 0 && offsetof(luciora_texture_desc, Height) == 4 &&
              offsetof(luciora_texture_desc, ArrayLayers) == 8 && offsetof(luciora_texture_desc, MipLevels) == 12 &&
              offsetof(luciora_texture_desc, Format) == 16 && offsetof(luciora_texture_desc, Flags) == 20);
static_assert(sizeof(luciora_texture_view_desc) == 16 && offsetof(luciora_texture_view_desc, BaseMipLevel) == 0 &&
              offsetof(luciora_texture_view_desc, MipLevelCount) == 4 && offsetof(luciora_texture_view_desc, BaseArrayLayer) == 8 &&
              offsetof(luciora_texture_view_desc, ArrayLayerCount) == 12);
static_assert(sizeof(luciora_texture_region) == 24 && offsetof(luciora_texture_region, MipLevel) == 0 && offsetof(luciora_texture_region, ArrayLayer) == 4 &&
              offsetof(luciora_texture_region, X) == 8 && offsetof(luciora_texture_region, Y) == 12 &&
              offsetof(luciora_texture_region, Width) == 16 && offsetof(luciora_texture_region, Height) == 20);
static_assert(sizeof(luciora_resource_stats) == 72 && offsetof(luciora_resource_stats, Textures) == 0 && offsetof(luciora_resource_stats, Views) == 8 &&
              offsetof(luciora_resource_stats, PendingUploads) == 16 && offsetof(luciora_resource_stats, PendingBytes) == 24 &&
              offsetof(luciora_resource_stats, RecordedUploads) == 32 && offsetof(luciora_resource_stats, DroppedUploads) == 40 &&
              offsetof(luciora_resource_stats, AutomaticFlushes) == 48 && offsetof(luciora_resource_stats, PeakStagingBytes) == 56 &&
              offsetof(luciora_resource_stats, PeakStagingCapacity) == 64);
static_assert(sizeof(luciora_atlas_sprite) == 48 && offsetof(luciora_atlas_sprite, Pixels) == 0 && offsetof(luciora_atlas_sprite, PixelCount) == 8 &&
              offsetof(luciora_atlas_sprite, SrcStridePixels) == 12 && offsetof(luciora_atlas_sprite, Frame0OffsetPixels) == 16 &&
              offsetof(luciora_atlas_sprite, Frame1OffsetPixels) == 20 && offsetof(luciora_atlas_sprite, DstX) == 24 && offsetof(luciora_atlas_sprite, DstY) == 28 &&
              offsetof(luciora_atlas_sprite, Width) == 32 && offsetof(luciora_atlas_sprite, Height) == 36 && offsetof(luciora_atlas_sprite, Padding) == 40 &&
              offsetof(luciora_atlas_sprite, Progress) == 44);
static_assert(sizeof(luciora_latency_timing_sample) == 112 && offsetof(luciora_latency_timing_sample, GpuRenderEndTimeUs) == 104);

int main() {
    constexpr auto kInvalid = LUCIORA_RUNTIME_INVALID_ARGUMENT;
    luciora_runtime_desc desc{};
    luciora_device_info info{};
    luciora_runtime* ctx{};
    luciora_surface* surface{};
    if (luciora_runtime_create(nullptr, &ctx, &info) != kInvalid || ctx) return 1;
    if (luciora_runtime_create(&desc, nullptr, &info) != kInvalid || luciora_runtime_create(&desc, &ctx, nullptr) != kInvalid) return 2;
    desc.Backend = 2;
    if (luciora_runtime_create(&desc, &ctx, &info) != kInvalid || ctx) return 3;
    desc = {.Flags = 4};
    if (luciora_runtime_create(&desc, &ctx, &info) != kInvalid || ctx) return 4;
    if (luciora_surface_create(nullptr, nullptr, &surface) != kInvalid || surface || luciora_surface_create(ctx, nullptr, nullptr) != kInvalid) return 5;
    if (luciora_surface_notify_hidden(nullptr) != kInvalid) return 6;
    luciora_pacing_desc pacing{.ReflexMode = LUCIORA_REFLEX_OFF};
    uint64_t id = 1;
    uint32_t paced = 1;
    luciora_frame* token{};
    if (luciora_frame_begin(nullptr, &pacing, &token, &id, &paced) != kInvalid || token || id || paced) return 7;
    if (luciora_frame_submit_ui(nullptr, nullptr) != kInvalid || luciora_texture_blit_atlas(nullptr, nullptr, 0, 0, nullptr, 0) != kInvalid) return 13;
    luciora_frame_cancel(nullptr);
    luciora_present_result result{1, 1};
    luciora_present_desc frame{.Width = 1, .Height = 1};
    if (luciora_frame_submit(nullptr, &frame, &result) != kInvalid || result.Presented || result.ReflexFallback) return 8;
    if (luciora_surface_set_latency_marker(nullptr, 1, 0) != kInvalid) return 9;
    uint32_t count = 999;
    if (luciora_surface_get_latency_timings(nullptr, nullptr, 0, &count) != kInvalid || count) return 10;
    luciora_surface_destroy(nullptr);
    luciora_texture* texture{};
    luciora_texture_view* view{};
    if (luciora_texture_create(nullptr, nullptr, &texture) != kInvalid || texture || luciora_texture_create(nullptr, nullptr, nullptr) != kInvalid) return 11;
    if (luciora_texture_view_create(nullptr, nullptr, nullptr, &view) != kInvalid || view) return 12;
    if (luciora_texture_upload(nullptr, nullptr, nullptr, nullptr, 0, 0) != kInvalid || luciora_runtime_flush_uploads(nullptr) != kInvalid) return 14;
    if (luciora_texture_view_readback(nullptr, nullptr, nullptr, nullptr, 0) != kInvalid || luciora_runtime_resource_stats(nullptr, nullptr) != kInvalid) return 15;
    luciora_texture_release(nullptr);
    luciora_texture_view_release(nullptr);
    luciora_runtime_destroy(nullptr);
}
