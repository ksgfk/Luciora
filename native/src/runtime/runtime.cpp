#include <luciora/runtime/runtime.h>

#include <algorithm>
#include <cstring>
#include <utility>

#include <radray/platform.h>
#include <radray/gpu_impl/factory.h>
#include <radray/logger.h>

namespace luciora {
namespace platform {

radray::shared_ptr<radray::gpu::Device> CreateD3D12Device(const radray::gpu::GpuValidationOptions& validation) {
#if defined(RADRAY_PLATFORM_WINDOWS)
    auto factory = radray::gpu::CreateDXGIFactory({});
    if (!factory) {
        RADRAY_ERR_LOG("Luciora could not create a DXGI factory");
        return nullptr;
    }
    radray::gpu::D3D12DeviceDescriptor desc;
    desc.Factory = factory.Get();
    return radray::gpu::CreateDevice(desc, validation).Release();
#else
    (void)validation;
    RADRAY_ERR_LOG("Luciora D3D12 requires Windows");
    return nullptr;
#endif
}

}  // namespace platform

namespace {

radray::shared_ptr<radray::gpu::InstanceVulkan> AcquireVulkan() {
    static radray::weak_ptr<radray::gpu::InstanceVulkan> active;
    if (auto existing = active.lock()) return existing;

    radray::gpu::VulkanInstanceDescriptor desc;
    desc.AppName = "Luciora";
    auto instance = radray::gpu::InitVulkanEnv(desc);
    if (!instance) {
        RADRAY_ERR_LOG("Luciora could not initialize Vulkan");
        return nullptr;
    }
    radray::shared_ptr<radray::gpu::InstanceVulkan> owner(instance.Get(), [](auto*) noexcept {
        radray::gpu::ShutdownVulkanEnv();
    });
    active = owner;
    return owner;
}

}  // namespace

radray::unique_ptr<Runtime> Runtime::Create(const lc_runtime_desc& desc) {
    radray::gpu::GpuValidationOptions validation;
    validation.IsEnabled = (desc.flags & LC_RUNTIME_FLAG_VALIDATION) != 0;
    radray::shared_ptr<radray::gpu::InstanceVulkan> vulkan;
    radray::shared_ptr<radray::gpu::Device> device;
    switch (desc.backend) {
        case LC_BACKEND_D3D12:
            device = platform::CreateD3D12Device(validation);
            break;
        case LC_BACKEND_VULKAN: {
            vulkan = AcquireVulkan();
            if (!vulkan) return nullptr;
            const radray::array queues{radray::gpu::VulkanCommandQueueDescriptor{radray::gpu::QueueType::Direct, 1, {}}};
            radray::gpu::VulkanDeviceDescriptor request;
            request.Queues = queues;
            device = radray::gpu::CreateDevice(request, validation).Release();
            break;
        }
        default:
            RADRAY_ERR_LOG("Luciora unknown backend {}", static_cast<uint32_t>(desc.backend));
            return nullptr;
    }
    const auto expected = desc.backend == LC_BACKEND_D3D12 ? radray::gpu::GpuBackend::D3D12 : radray::gpu::GpuBackend::Vulkan;
    if (!device || device->GetBackend() != expected || !device->GetCommandQueue(radray::gpu::QueueType::Direct)) {
        RADRAY_ERR_LOG("Luciora could not create the requested device with a direct queue for backend {}", static_cast<uint32_t>(desc.backend));
        return nullptr;
    }

    const auto& caps = device->GetCapabilities();
    const auto& name = caps.Detail.GpuName;
    lc_device_info info{};
    info.struct_size = sizeof(info);
    info.backend = desc.backend;
    info.vendor_id = caps.Detail.VendorId;
    info.direct_queue_count = caps.Queues[static_cast<size_t>(radray::gpu::QueueType::Direct)].CreatedCount;
    info.max_texture_2d_dimension = caps.Limits.MaxTexture2DDimension;
    info.timestamp_queries = caps.Features.TimestampQueries ? 1u : 0u;
    if (name.empty() || info.direct_queue_count == 0) {
        RADRAY_ERR_LOG("Luciora device capabilities lack a name or direct queue");
        return nullptr;
    }
    // Never split a UTF-8 sequence when reserving space for the terminator.
    auto length = std::min(name.size(), sizeof(info.device_name) - 1);
    while (length < name.size() && length > 0 && (static_cast<unsigned char>(name[length]) & 0xc0u) == 0x80u) --length;
    std::memcpy(info.device_name, name.data(), length);
    return radray::unique_ptr<Runtime>(new Runtime(std::move(vulkan), std::move(device), info));
}

Runtime::Runtime(radray::shared_ptr<radray::gpu::InstanceVulkan> vulkan,
                 radray::shared_ptr<radray::gpu::Device> device, const lc_device_info& info) noexcept
    : _vulkan(std::move(vulkan)), _device(std::move(device)), _info(info) {}

const lc_device_info& Runtime::GetDeviceInfo() const noexcept {
    return _info;
}

}  // namespace luciora
