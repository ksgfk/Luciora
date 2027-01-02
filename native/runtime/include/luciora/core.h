#pragma once

#include <luciora/status.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct luciora_runtime luciora_runtime;

enum luciora_runtime_flag {
    LUCIORA_RUNTIME_NONE = 0,
    LUCIORA_RUNTIME_VALIDATION = 1u << 0,
    LUCIORA_RUNTIME_PCL_STATS = 1u << 1
};

enum luciora_backend {
    LUCIORA_BACKEND_VULKAN = 0,
    LUCIORA_BACKEND_D3D12 = 1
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

LUCIORA_RUNTIME_API int32_t luciora_runtime_create(const luciora_runtime_desc* desc, luciora_runtime** out_runtime, luciora_device_info* out_info);
LUCIORA_RUNTIME_API void luciora_runtime_destroy(luciora_runtime* runtime);

#ifdef __cplusplus
}
#endif
