#include <radray/platform.h>
#ifdef RADRAY_PLATFORM_WINDOWS
#define NOMINMAX
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <bit>
#include <radray/gpu/external_resource.h>
#include <raynium/abi/runtime_handle.h>

namespace {
struct QueueGate {
    radray::unique_ptr<radray::gpu::Fence> WaitFence;
    Microsoft::WRL::ComPtr<ID3D12Fence> SignalFence;
};

// A shared D3D12 fence can be signalled on the CPU and waited on by either backend.
HRESULT CreateSignalFence(const radray::gpu::ExternalDeviceIdentity& identity, ID3D12Fence** fence, HANDLE* shared) {
    Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
    HRESULT result = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(result)) return result;
    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    result = factory->EnumAdapterByLuid(std::bit_cast<LUID>(identity.Luid), IID_PPV_ARGS(&adapter));
    if (FAILED(result)) return result;
    Microsoft::WRL::ComPtr<ID3D12Device> device;
    result = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device));
    if (FAILED(result)) return result;
    result = device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(fence));
    if (FAILED(result)) return result;
    return device->CreateSharedHandle(*fence, nullptr, GENERIC_ALL, nullptr, shared);
}
}  // namespace

extern "C" __declspec(dllexport) int setQueueGate(rn_runtime* runtime, QueueGate** gate, int hold) noexcept {
    if (!runtime || !gate) return E_POINTER;
    auto& queue = runtime->Runtime->GetQueue();
    if (!hold) {
        if (!*gate) return E_INVALIDARG;
        radray::unique_ptr<QueueGate> owned(std::exchange(*gate, nullptr));
        const HRESULT result = owned->SignalFence->Signal(1);
        if (SUCCEEDED(result)) queue.Wait();
        return result;
    }
    auto& device = runtime->Runtime->GetDevice();
    if (*gate) return E_INVALIDARG;
    radray::gpu::ExternalDeviceIdentity identity{};
    if (!runtime->Fences.GetIdentity(device, identity)) return E_FAIL;
    Microsoft::WRL::ComPtr<ID3D12Fence> signal;
    HANDLE handle{};
    HRESULT result = CreateSignalFence(identity, signal.GetAddressOf(), &handle);
    if (FAILED(result)) return result;
    radray::gpu::OwnedExternalHandle shared(radray::gpu::BorrowedExternalHandle::Win32(handle));
    auto fence = runtime->Fences.Import(device, shared.Borrow(), {radray::gpu::ExternalFenceHandleType::D3D12Fence, identity, {}});
    if (!fence) return E_FAIL;
    auto owned = radray::make_unique<QueueGate>(std::move(fence), std::move(signal));
    radray::gpu::FenceWaitDescriptor wait{owned->WaitFence.get(), 1};
    if (!queue.Submit({.WaitFences = {&wait, 1}})) return E_FAIL;
    *gate = owned.release();
    return S_OK;
}
#else
#include <radray/gpu/external_resource.h>
#include <radray/scope_guard.h>
#include <raynium/abi/runtime_handle.h>
#include <vulkan/vulkan.h>
#include <unistd.h>
#include <algorithm>
#include <utility>

namespace {
class QueueGate final {
public:
    static radray::unique_ptr<QueueGate> Create(radray::unique_ptr<radray::gpu::Fence> fence, const radray::gpu::ExternalFenceExport& exported) {
        VkApplicationInfo app{};
        app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        app.apiVersion = VK_API_VERSION_1_2;
        VkInstanceCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        ci.pApplicationInfo = &app;
        VkInstance instance{};
        if (vkCreateInstance(&ci, nullptr, &instance) != VK_SUCCESS) return {};
        auto destroyInstance = radray::MakeScopeGuard([&]() noexcept { if (instance) vkDestroyInstance(instance, nullptr); });
        uint32_t count{};
        if (vkEnumeratePhysicalDevices(instance, &count, nullptr) != VK_SUCCESS || !count) return {};
        radray::vector<VkPhysicalDevice> adapters(count);
        if (vkEnumeratePhysicalDevices(instance, &count, adapters.data()) != VK_SUCCESS) return {};
        VkPhysicalDevice physical{};
        for (auto adapter : adapters) {
            VkPhysicalDeviceIDProperties id{};
            id.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
            VkPhysicalDeviceProperties2 props{};
            props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
            props.pNext = &id;
            vkGetPhysicalDeviceProperties2(adapter, &props);
            if (std::equal(std::begin(id.deviceUUID), std::end(id.deviceUUID), exported.Info.Device.DeviceUuid.begin())) {
                physical = adapter;
                break;
            }
        }
        if (!physical) return {};
        const float priority = 1.f;
        VkDeviceQueueCreateInfo queue{};
        queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queue.queueFamilyIndex = 0;
        queue.queueCount = 1;
        queue.pQueuePriorities = &priority;
        VkPhysicalDeviceTimelineSemaphoreFeatures timeline{};
        timeline.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES;
        timeline.timelineSemaphore = VK_TRUE;
        const char* extension = VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME;
        VkDeviceCreateInfo dc{};
        dc.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        dc.pNext = &timeline;
        dc.queueCreateInfoCount = 1;
        dc.pQueueCreateInfos = &queue;
        dc.enabledExtensionCount = 1;
        dc.ppEnabledExtensionNames = &extension;
        VkDevice device{};
        if (vkCreateDevice(physical, &dc, nullptr, &device) != VK_SUCCESS) return {};
        auto destroyDevice = radray::MakeScopeGuard([&]() noexcept { if (device) vkDestroyDevice(device, nullptr); });
        auto importFd = reinterpret_cast<PFN_vkImportSemaphoreFdKHR>(vkGetDeviceProcAddr(device, "vkImportSemaphoreFdKHR"));
        if (!importFd) return {};
        VkSemaphoreTypeCreateInfo type{};
        type.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
        type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        VkSemaphoreCreateInfo sc{};
        sc.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        sc.pNext = &type;
        VkSemaphore semaphore{};
        if (vkCreateSemaphore(device, &sc, nullptr, &semaphore) != VK_SUCCESS) return {};
        auto destroySemaphore = radray::MakeScopeGuard([&]() noexcept { if (semaphore) vkDestroySemaphore(device, semaphore, nullptr); });
        const int fd = dup(static_cast<int>(exported.Handle.Borrow().Value));
        if (fd < 0) return {};
        VkImportSemaphoreFdInfoKHR fdInfo{};
        fdInfo.sType = VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR;
        fdInfo.semaphore = semaphore;
        fdInfo.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT;
        fdInfo.fd = fd;
        if (importFd(device, &fdInfo) != VK_SUCCESS) {
            close(fd);
            return {};
        }
        auto result = radray::unique_ptr<QueueGate>(new QueueGate(std::move(fence), instance, device, semaphore));
        semaphore = VK_NULL_HANDLE;
        device = VK_NULL_HANDLE;
        instance = VK_NULL_HANDLE;
        return result;
    }

    ~QueueGate() {
        vkDestroySemaphore(_device, _semaphore, nullptr);
        vkDestroyDevice(_device, nullptr);
        vkDestroyInstance(_instance, nullptr);
    }
    bool Signal() const noexcept {
        VkSemaphoreSignalInfo signal{};
        signal.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO;
        signal.semaphore = _semaphore;
        signal.value = 1;
        return vkSignalSemaphore(_device, &signal) == VK_SUCCESS;
    }
    radray::unique_ptr<radray::gpu::Fence> WaitFence;

private:
    QueueGate(radray::unique_ptr<radray::gpu::Fence> fence, VkInstance instance, VkDevice device, VkSemaphore semaphore)
        : WaitFence(std::move(fence)), _instance(instance), _device(device), _semaphore(semaphore) {}
    VkInstance _instance;
    VkDevice _device;
    VkSemaphore _semaphore;
};
}  // namespace

extern "C" __attribute__((visibility("default"))) int setQueueGate(rn_runtime* runtime, QueueGate** gate, int hold) noexcept {
    if (!runtime || !gate) return -1;
    auto& queue = runtime->Runtime->GetQueue();
    if (!hold) {
        if (!*gate) return -1;
        radray::unique_ptr<QueueGate> owned(std::exchange(*gate, nullptr));
        if (!owned->Signal()) return -1;
        queue.Wait();
        return 0;
    }
    if (*gate) return -1;
    radray::unique_ptr<radray::gpu::Fence> fence;
    radray::gpu::ExternalFenceExport exported{};
    auto status = runtime->Fences.Export(runtime->Runtime->GetDevice(), radray::gpu::ExternalFenceHandleType::OpaqueFd, fence, exported);
    if (status == raynium::ExternalFenceResult::Unsupported) return 2;
    if (status != raynium::ExternalFenceResult::Success) return -1;
    auto owned = QueueGate::Create(std::move(fence), exported);
    if (!owned) return -1;
    radray::gpu::FenceWaitDescriptor wait{owned->WaitFence.get(), 1};
    if (!queue.Submit({.WaitFences = {&wait, 1}})) return -1;
    *gate = owned.release();
    return 0;
}
#endif
