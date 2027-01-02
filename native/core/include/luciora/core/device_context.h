#pragma once
#include <luciora/core/shader_binder.h>
#include <radray/profiler.h>

namespace luciora {

enum class DeviceStatus {
    Ok,
    Unsupported,
    Invalid,
    Timeout,
    Lost,
    Error
};

struct DeviceInfo {
    char GpuName[256], DriverVersion[128];
    uint64_t MaxBufferSize, DeviceLocalBytes;
    uint32_t VendorId, DeviceType;  // Other=0, Integrated=1, Discrete=2, Virtual=3, CPU=4
    uint32_t MaxTextureSize, MinUniformOffsetAlignment, MaxAnisotropy, MaxDrawIndirectCount;
    uint32_t LowLatencySupported, Reserved;
};

struct RuntimeDevice {
    radray::ScopedProfiler Profiler;
    radray::unique_ptr<radray::Environment> Environment;
    radray::unique_ptr<radray::DeviceContext> Device;
    std::unique_ptr<luciora::ShaderAbiBinder> Shaders;
    DeviceStatus Initialize(gpu::GpuBackend backend, gpu::NativeSurfaceHandle window, bool validation);
    DeviceInfo Info() const noexcept;
};

}  // namespace luciora
