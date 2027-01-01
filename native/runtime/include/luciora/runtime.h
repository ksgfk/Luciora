#pragma once

#include <stdint.h>

#if defined(_WIN32)
#ifdef LUCIORA_RUNTIME_EXPORTS
#define LUCIORA_RUNTIME_API __declspec(dllexport)
#else
#define LUCIORA_RUNTIME_API __declspec(dllimport)
#endif
#else
#define LUCIORA_RUNTIME_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct luciora_runtime luciora_runtime;
typedef struct luciora_surface luciora_surface;

enum luciora_runtime_status {
    LUCIORA_RUNTIME_OK = 0,
    LUCIORA_RUNTIME_UNSUPPORTED = 1,
    LUCIORA_RUNTIME_INVALID_ARGUMENT = 2,
    LUCIORA_RUNTIME_TIMEOUT = 3,
    LUCIORA_RUNTIME_DEVICE_LOST = 4,
    LUCIORA_RUNTIME_ERROR = 5
};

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

enum luciora_runtime_flag {
    LUCIORA_RUNTIME_NONE = 0,
    LUCIORA_RUNTIME_VALIDATION = 1u << 0,
    LUCIORA_RUNTIME_PCL_STATS = 1u << 1
};

enum luciora_backend {
    LUCIORA_BACKEND_VULKAN = 0,
    LUCIORA_BACKEND_D3D12 = 1
};

enum luciora_reflex_mode {
    LUCIORA_REFLEX_DISABLED = 0,
    LUCIORA_REFLEX_OFF = 1,
    LUCIORA_REFLEX_ON = 2,
    LUCIORA_REFLEX_ON_BOOST = 3
};

enum luciora_frame_flag {
    LUCIORA_FRAME_FORCE_RECREATE = 1u << 0
};

// Windows x64, one runtime and one window on the main thread. Destroy the
// surface before both its HWND and the runtime. The backend is fixed at creation.
typedef struct luciora_runtime_desc {
    void* CompatibleHwnd;     // Optional Vulkan presentation probe, only used during device selection.
    uint32_t Flags, Backend;  // Zero-initialized descriptors select Vulkan.
} luciora_runtime_desc;

typedef struct luciora_device_info {
    char GpuName[256], DriverVersion[128];
    uint64_t MaxBufferSize, DeviceLocalBytes;
    uint32_t VendorId, DeviceType;  // Other=0, Integrated=1, Discrete=2, Virtual=3, CPU=4
    uint32_t MaxTextureSize, MinUniformOffsetAlignment, MaxAnisotropy, MaxDrawIndirectCount;
    uint32_t LowLatencySupported, Reserved;
} luciora_device_info;

typedef struct luciora_pacing_desc {
    uint64_t WaitTimeoutMs;
    uint32_t ReflexMode, MinimumIntervalUs, Vsync, Reserved;
} luciora_pacing_desc;

typedef struct luciora_frame_desc {
    uint64_t FrameId;  // From begin_frame (including LUCIORA_REFLEX_DISABLED), or zero for an unpaced redraw.
    luciora_pacing_desc Pacing;
    uint32_t Width, Height;
    float ClearColor[4];
    uint32_t Flags, Reserved;
} luciora_frame_desc;

typedef struct luciora_present_result {
    uint32_t Presented, ReflexFallback;
} luciora_present_result;

typedef struct luciora_latency_timing_sample {
    uint64_t FrameId, InputSampleTimeUs, SimulationStartTimeUs, SimulationEndTimeUs;
    uint64_t RenderSubmitStartTimeUs, RenderSubmitEndTimeUs, PresentStartTimeUs, PresentEndTimeUs;
    uint64_t DriverStartTimeUs, DriverEndTimeUs, OsRenderQueueStartTimeUs, OsRenderQueueEndTimeUs;
    uint64_t GpuRenderStartTimeUs, GpuRenderEndTimeUs;
} luciora_latency_timing_sample;

LUCIORA_RUNTIME_API int32_t luciora_runtime_create(const luciora_runtime_desc* desc, luciora_runtime** out_runtime, luciora_device_info* out_info);
LUCIORA_RUNTIME_API void luciora_runtime_destroy(luciora_runtime* runtime);
LUCIORA_RUNTIME_API int32_t luciora_surface_create(luciora_runtime* runtime, void* hwnd, luciora_surface** out_surface);
LUCIORA_RUNTIME_API void luciora_surface_destroy(luciora_surface* surface);
LUCIORA_RUNTIME_API int32_t luciora_surface_notify_hidden(luciora_surface* surface);
LUCIORA_RUNTIME_API int32_t luciora_surface_begin_frame(luciora_surface* surface, const luciora_pacing_desc* pacing, uint64_t* out_frame_id, uint32_t* out_paced);
LUCIORA_RUNTIME_API int32_t luciora_surface_present(luciora_surface* surface, const luciora_frame_desc* desc, luciora_present_result* out_result);
LUCIORA_RUNTIME_API int32_t luciora_surface_set_latency_marker(luciora_surface* surface, uint64_t frame_id, uint32_t marker);
LUCIORA_RUNTIME_API int32_t luciora_surface_get_latency_timings(luciora_surface* surface, luciora_latency_timing_sample* samples, uint32_t capacity, uint32_t* out_count);

#ifdef __cplusplus
}
#endif
