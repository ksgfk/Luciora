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

extern "C" __declspec(dllexport) HRESULT setQueueGate(rn_runtime* runtime, QueueGate** gate, int hold) noexcept {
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
    auto extension = device.CreateExternalResourceExtension().Release();
    if (!extension) return E_NOINTERFACE;
    auto adapter = extension->GetDeviceIdentity();
    auto* identity = std::get_if<radray::gpu::ExternalDeviceIdentity>(&adapter);
    if (!identity) return E_FAIL;
    Microsoft::WRL::ComPtr<ID3D12Fence> signal;
    HANDLE handle{};
    HRESULT result = CreateSignalFence(*identity, signal.GetAddressOf(), &handle);
    if (FAILED(result)) return result;
    radray::gpu::OwnedExternalHandle shared(reinterpret_cast<uintptr_t>(handle));
    auto imported = extension->ImportFence(shared.Borrow(), {radray::gpu::ExternalFenceHandleType::D3D12Fence, *identity, {}});
    auto* fence = std::get_if<radray::unique_ptr<radray::gpu::Fence>>(&imported);
    if (!fence) return E_FAIL;
    auto owned = radray::make_unique<QueueGate>(std::move(*fence), std::move(signal));
    radray::gpu::FenceWaitDescriptor wait{owned->WaitFence.get(), 1};
    if (!queue.Submit({.WaitFences = {&wait, 1}})) return E_FAIL;
    *gate = owned.release();
    return S_OK;
}
