#pragma once

#include <radray/types.h>
#include <radray/gpu/bootstrap.h>
#include <luciora/bridge.h>

namespace luciora {

class Runtime final {
public:
    // The bridge serializes creation and destruction around RadRay's global Vulkan environment.
    static radray::unique_ptr<Runtime> Create(const lc_runtime_desc& desc);
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    const lc_device_info& GetDeviceInfo() const noexcept;

private:
    Runtime(radray::shared_ptr<radray::gpu::InstanceVulkan> vulkan,
            radray::shared_ptr<radray::gpu::Device> device, const lc_device_info& info) noexcept;

    // The device must be destroyed before the last reference to its instance.
    radray::shared_ptr<radray::gpu::InstanceVulkan> _vulkan;
    radray::shared_ptr<radray::gpu::Device> _device;
    lc_device_info _info;
};

}  // namespace luciora
