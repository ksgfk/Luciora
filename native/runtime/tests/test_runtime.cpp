#include <luciora/runtime.h>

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
static_assert(sizeof(luciora_frame_desc) == 64 && offsetof(luciora_frame_desc, Pacing) == 8 &&
              offsetof(luciora_frame_desc, Width) == 32 && offsetof(luciora_frame_desc, Height) == 36 &&
              offsetof(luciora_frame_desc, ClearColor) == 40 && offsetof(luciora_frame_desc, Flags) == 56 &&
              offsetof(luciora_frame_desc, Reserved) == 60);
static_assert(sizeof(luciora_present_result) == 8 && offsetof(luciora_present_result, ReflexFallback) == 4);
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
    if (luciora_surface_begin_frame(nullptr, &pacing, &id, &paced) != kInvalid || id || paced) return 7;
    luciora_present_result result{1, 1};
    luciora_frame_desc frame{.Width = 1, .Height = 1};
    if (luciora_surface_present(nullptr, &frame, &result) != kInvalid || result.Presented || result.ReflexFallback) return 8;
    if (luciora_surface_set_latency_marker(nullptr, 1, 0) != kInvalid) return 9;
    uint32_t count = 999;
    if (luciora_surface_get_latency_timings(nullptr, nullptr, 0, &count) != kInvalid || count) return 10;
    luciora_surface_destroy(nullptr);
    luciora_runtime_destroy(nullptr);
}
