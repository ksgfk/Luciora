#include <luciora/core/device_context.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <memory>
#include <string_view>
#include <radray/gpu/capabilities.h>
#include <radray/gpu_impl/backend/vulkan_impl.h>
#include <radray/gpu_impl/rhi_validation.h>

namespace luciora {
namespace {
template <size_t N>
void copyString(char (&dest)[N], std::string_view value) noexcept {
    size_t size = std::min(N - 1, value.size());
    while (size && size < value.size() && (value[size] & 0xc0) == 0x80) --size;
    std::copy_n(value.begin(), size, dest);
    dest[size] = '\0';
}

}  // namespace
DeviceInfo RuntimeDevice::Info() const noexcept {
    auto& device = Device->GetDevice();
    const auto& caps = device.GetCapabilities();
    DeviceInfo info{};
    copyString(info.GpuName, caps.Detail.GpuName);
    copyString(info.DriverVersion, caps.Detail.DriverVersion);
    info.MaxBufferSize = device.GetCapability(gpu::capabilities::MaxBufferSize);
    info.DeviceLocalBytes = caps.Memory.DeviceLocalBytes;
    info.VendorId = caps.Detail.VendorId;
    if (device.GetBackend() == gpu::GpuBackend::D3D12) {
        // DXGI reports software adapters and D3D12 exposes UMA through the memory topology.
        const auto arch = caps.Memory.Architecture;
        const bool uma = arch == gpu::MemoryArchitecture::IntegratedUMA || arch == gpu::MemoryArchitecture::CacheCoherentUMA;
        info.DeviceType = uma ? 1u : 2u;
        if (caps.Detail.IsSoftware) info.DeviceType = 4;
    } else if (auto* vk = dynamic_cast<gpu::vulkan::DeviceVulkan*>(gpu::detail::UnwrapValidationObject(&device).Get())) {
        const auto type = vk->Properties.deviceType;
        if (type >= VK_PHYSICAL_DEVICE_TYPE_OTHER && type <= VK_PHYSICAL_DEVICE_TYPE_CPU) info.DeviceType = static_cast<uint32_t>(type);
        const auto& driver = vk->ExtProperties.Vulkan12;
        if (driver.driverInfo[0]) copyString(info.DriverVersion, driver.driverInfo);
    }
    info.MaxTextureSize = device.GetCapability(gpu::capabilities::MaxTexture2DDimension);
    info.MinUniformOffsetAlignment = static_cast<uint32_t>(device.GetCapability(gpu::capabilities::CBufferOffsetAlignment));
    info.MaxAnisotropy = static_cast<uint32_t>(std::min(16.f, device.GetCapability(gpu::capabilities::MaxSamplerAnisotropy)));
    info.MaxDrawIndirectCount = device.GetCapability(gpu::capabilities::MaxDrawIndirectCount);
    info.LowLatencySupported = device.GetCapability(gpu::capabilities::LowLatency) ? 1 : 0;
    return info;
}

DeviceStatus RuntimeDevice::Initialize(gpu::GpuBackend backend, gpu::NativeSurfaceHandle window, bool validation) {
    Environment = radray::Environment::Create(backend, validation, "Luciora").Release();
    if (!Environment) return DeviceStatus::Error;
    Device = radray::DeviceContext::Create(*Environment, window).Release();
    if (!Device) return DeviceStatus::Unsupported;
    Shaders = luciora::ShaderAbiBinder::Create(*Device, validation);
    if (!Shaders) return DeviceStatus::Error;
    if (validation) {
        std::string diagnostic;
        if (!Shaders->CompileFullscreen(diagnostic)) {
            std::fprintf(stderr, "Luciora raster validation: %s\n", diagnostic.c_str());
            return DeviceStatus::Error;
        }
    }
    return DeviceStatus::Ok;
}
}  // namespace luciora
