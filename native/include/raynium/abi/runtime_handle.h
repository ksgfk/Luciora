#pragma once

#include <radray/gpu/external_resource.h>
#include <radray/runtime/gpu_device.h>
#include <raynium/bridge.h>

namespace raynium {
enum class ExternalFenceResult { Success,
                                 Unsupported,
                                 Failed };

// RadRay diagnostics use the allocating image's private allocator. Only handles and value metadata cross images.
struct RuntimeFenceInterop {
    bool (*GetIdentity)(radray::gpu::Device&, radray::gpu::ExternalDeviceIdentity&) noexcept;
    radray::unique_ptr<radray::gpu::Fence> (*Import)(radray::gpu::Device&, radray::gpu::BorrowedExternalHandle, const radray::gpu::ExternalFenceInfo&) noexcept;
    ExternalFenceResult (*Export)(radray::gpu::Device&, radray::gpu::ExternalFenceHandleType, radray::unique_ptr<radray::gpu::Fence>&, radray::gpu::ExternalFenceExport&) noexcept;
};
extern const RuntimeFenceInterop RuntimeFences;
}  // namespace raynium

struct rn_runtime {
    radray::unique_ptr<radray::DeviceContext> Runtime;
    rn_renderer* Renderer{};
    rn_device_info Info{};
    const raynium::RuntimeFenceInterop& Fences = raynium::RuntimeFences;
};
