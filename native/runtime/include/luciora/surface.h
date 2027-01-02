#pragma once

#include <luciora/core.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct luciora_surface luciora_surface;

enum luciora_latency_marker {
    LUCIORA_SIMULATION_START = 0,
    LUCIORA_SIMULATION_END = 1,
    LUCIORA_RENDER_SUBMIT_START = 2,
    LUCIORA_RENDER_SUBMIT_END = 3,
    LUCIORA_PRESENT_START = 4,
    LUCIORA_PRESENT_END = 5,
    LUCIORA_INPUT_SAMPLE = 6,
    LUCIORA_TRIGGER_FLASH = 7
};

enum luciora_reflex_mode {
    LUCIORA_REFLEX_DISABLED = 0,
    LUCIORA_REFLEX_OFF = 1,
    LUCIORA_REFLEX_ON = 2,
    LUCIORA_REFLEX_ON_BOOST = 3
};

typedef struct luciora_pacing_desc {
    uint64_t WaitTimeoutMs;
    uint32_t ReflexMode, MinimumIntervalUs, Vsync, Reserved;
} luciora_pacing_desc;

typedef struct luciora_latency_timing_sample {
    uint64_t FrameId, InputSampleTimeUs, SimulationStartTimeUs, SimulationEndTimeUs;
    uint64_t RenderSubmitStartTimeUs, RenderSubmitEndTimeUs, PresentStartTimeUs, PresentEndTimeUs;
    uint64_t DriverStartTimeUs, DriverEndTimeUs, OsRenderQueueStartTimeUs, OsRenderQueueEndTimeUs;
    uint64_t GpuRenderStartTimeUs, GpuRenderEndTimeUs;
} luciora_latency_timing_sample;

LUCIORA_RUNTIME_API int32_t luciora_surface_create(luciora_runtime* runtime, void* hwnd, luciora_surface** out_surface);
LUCIORA_RUNTIME_API void luciora_surface_destroy(luciora_surface* surface);
LUCIORA_RUNTIME_API int32_t luciora_surface_notify_hidden(luciora_surface* surface);
LUCIORA_RUNTIME_API int32_t luciora_surface_set_latency_marker(luciora_surface* surface, uint64_t frame_id, uint32_t marker);
LUCIORA_RUNTIME_API int32_t luciora_surface_get_latency_timings(luciora_surface* surface, luciora_latency_timing_sample* samples, uint32_t capacity, uint32_t* out_count);

#ifdef __cplusplus
}
#endif
