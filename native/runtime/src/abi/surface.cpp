#include <luciora/surface.h>
#include "../runtime_context.h"
#include "../frame_session.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>

namespace gpu = radray::gpu;

static_assert(sizeof(luciora_pacing_desc) == 24 && offsetof(luciora_pacing_desc, ReflexMode) == 8 &&
              offsetof(luciora_pacing_desc, MinimumIntervalUs) == 12 && offsetof(luciora_pacing_desc, Vsync) == 16 &&
              offsetof(luciora_pacing_desc, Reserved) == 20);
static_assert(sizeof(luciora_latency_timing_sample) == 112 && offsetof(luciora_latency_timing_sample, GpuRenderEndTimeUs) == 104);
static_assert(sizeof(gpu::LatencyTimingSample) == sizeof(luciora_latency_timing_sample));
static_assert(static_cast<int>(radray::LowLatencyMode::ReflexBoost) == LUCIORA_REFLEX_ON_BOOST);
static_assert(static_cast<int>(gpu::LatencyMarker::TriggerFlash) == LUCIORA_TRIGGER_FLASH);

int32_t luciora_surface_create(luciora_runtime* runtime, void* hwnd, luciora_surface** out_surface) {
    if (!out_surface) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    *out_surface = nullptr;
    if (!runtime || !hwnd || runtime->Surface) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    try {
        auto surface = std::make_unique<luciora_surface>(*runtime);
        auto result = surface->Initialize(hwnd);
        if (result != luciora::DeviceStatus::Ok) return luciora::status(result);
        runtime->Surface = std::move(surface);
        *out_surface = runtime->Surface.get();
        return LUCIORA_RUNTIME_OK;
    } catch (...) {
        return LUCIORA_RUNTIME_ERROR;
    }
}

void luciora_surface_destroy(luciora_surface* surface) {
    if (surface) surface->Runtime.Surface.reset();
}

int32_t luciora_surface_notify_hidden(luciora_surface* surface) {
    if (!surface) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    surface->Frame.Session.Cancel();
    return luciora::status(surface->Session.Hide());
}

int32_t luciora_surface_set_latency_marker(luciora_surface* surface, uint64_t frame_id, uint32_t marker) {
    if (!surface || !frame_id || marker > LUCIORA_TRIGGER_FLASH) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    return luciora::status(surface->Session.SetMarker(frame_id, static_cast<gpu::LatencyMarker>(marker)));
}

int32_t luciora_surface_get_latency_timings(luciora_surface* surface, luciora_latency_timing_sample* samples, uint32_t capacity, uint32_t* out_count) {
    if (!out_count) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    *out_count = 0;
    if (!surface || (capacity && !samples)) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    std::array<gpu::LatencyTimingSample, 64> buffer;
    const auto status = surface->Session.Timings(std::span{buffer}.first(std::min<size_t>(capacity, buffer.size())), *out_count);
    for (size_t i = 0; i < *out_count; ++i) samples[i] = std::bit_cast<luciora_latency_timing_sample>(buffer[i]);
    return luciora::status(status);
}
