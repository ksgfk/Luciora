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

enum luciora_vulkan_borrow_flag {
    LUCIORA_VULKAN_BORROW_NONE = 0,
    LUCIORA_VULKAN_BORROW_VULKAN_VALIDATION = 1u << 0,
    LUCIORA_VULKAN_BORROW_RHI_VALIDATION = 1u << 1,
    LUCIORA_VULKAN_BORROW_PCL_STATS = 1u << 2
};

typedef struct luciora_vulkan_queue_desc {
    void* Queue;
    uint32_t Type;  // Direct=0, Compute=1, Copy=2
    uint32_t FamilyIndex, QueueIndex, Reserved;
} luciora_vulkan_queue_desc;

typedef struct luciora_vulkan_features {
    uint32_t TimelineSemaphore, PresentId, PresentId2;
    uint32_t MultiDrawIndirect, DrawIndirectFirstInstance, SamplerAnisotropy, FillModeNonSolid;
    uint32_t ShaderDrawParameters, HostQueryReset, Synchronization2, VertexAttributeInstanceRateDivisor, MultiDraw;
} luciora_vulkan_features;

// x64 ABI v1. Arrays and UTF-8 strings are read only during create. The host
// owns all Vulkan handles; serialize all calls on the render thread. Disable
// and drain the old swapchain before destroying it. Destroy runtime before device.
typedef struct luciora_vulkan_borrow_desc {
    uint32_t StructSize, AbiVersion;
    void* Instance;
    void* GetInstanceProcAddr;
    void* PhysicalDevice;
    void* Device;
    const luciora_vulkan_queue_desc* Queues;
    const char* const* InstanceExtensions;
    const char* const* DeviceExtensions;
    uint32_t QueueCount, InstanceExtensionCount, DeviceExtensionCount;
    uint32_t Flags;  // bitmask of luciora_vulkan_borrow_flag
    luciora_vulkan_features Features;
} luciora_vulkan_borrow_desc;

typedef struct luciora_latency_timing_sample {
    uint64_t FrameId, InputSampleTimeUs, SimulationStartTimeUs, SimulationEndTimeUs;
    uint64_t RenderSubmitStartTimeUs, RenderSubmitEndTimeUs, PresentStartTimeUs, PresentEndTimeUs;
    uint64_t DriverStartTimeUs, DriverEndTimeUs, OsRenderQueueStartTimeUs, OsRenderQueueEndTimeUs;
    uint64_t GpuRenderStartTimeUs, GpuRenderEndTimeUs;
} luciora_latency_timing_sample;

LUCIORA_RUNTIME_API int32_t luciora_runtime_create_borrowed_vulkan(const luciora_vulkan_borrow_desc* desc, luciora_runtime** out_runtime);
LUCIORA_RUNTIME_API void luciora_runtime_destroy(luciora_runtime* runtime);
LUCIORA_RUNTIME_API uint32_t luciora_runtime_has_low_latency(const luciora_runtime* runtime);
LUCIORA_RUNTIME_API int32_t luciora_runtime_set_sleep_mode(luciora_runtime* runtime, uint64_t swapchain, uint32_t enabled, uint32_t boost, uint32_t interval_us);
LUCIORA_RUNTIME_API int32_t luciora_runtime_sleep(luciora_runtime* runtime, uint64_t swapchain, uint64_t timeout_ns);
LUCIORA_RUNTIME_API int32_t luciora_runtime_set_latency_marker(luciora_runtime* runtime, uint64_t swapchain, uint64_t frame_id, uint32_t marker);
LUCIORA_RUNTIME_API int32_t luciora_runtime_get_latency_timings(luciora_runtime* runtime, uint64_t swapchain, luciora_latency_timing_sample* samples, uint32_t capacity, uint32_t* out_count);

#ifdef __cplusplus
}
#endif
