#include <raynium/abi/runtime_handle.h>

namespace raynium {
namespace {
bool GetIdentity(radray::gpu::Device& device, radray::gpu::ExternalDeviceIdentity& identity) noexcept {
    auto extension = device.CreateExternalResourceExtension().Release();
    if (!extension) return false;
    auto result = extension->GetDeviceIdentity();
    auto* value = std::get_if<radray::gpu::ExternalDeviceIdentity>(&result);
    if (!value) return false;
    identity = *value;
    return true;
}

radray::unique_ptr<radray::gpu::Fence> ImportFence(radray::gpu::Device& device, radray::gpu::BorrowedExternalHandle handle, const radray::gpu::ExternalFenceInfo& info) noexcept {
    auto extension = device.CreateExternalResourceExtension().Release();
    if (!extension) return {};
    auto result = extension->ImportFence(handle, info);
    auto* value = std::get_if<radray::unique_ptr<radray::gpu::Fence>>(&result);
    return value ? std::move(*value) : nullptr;
}

ExternalFenceResult ExportFence(radray::gpu::Device& device, radray::gpu::ExternalFenceHandleType type, radray::unique_ptr<radray::gpu::Fence>& fence, radray::gpu::ExternalFenceExport& exported) noexcept {
    auto extension = device.CreateExternalResourceExtension().Release();
    if (!extension) return ExternalFenceResult::Unsupported;
    auto support = extension->QueryFenceSupport(type);
    if (!support.CanCreateExportable || !support.CanImport) return ExternalFenceResult::Unsupported;
    auto created = extension->CreateExportableFence({type, 0});
    auto* value = std::get_if<radray::unique_ptr<radray::gpu::Fence>>(&created);
    if (!value) return ExternalFenceResult::Failed;
    auto result = extension->ExportFence(value->get());
    auto* handle = std::get_if<radray::gpu::ExternalFenceExport>(&result);
    if (!handle) return ExternalFenceResult::Failed;
    exported = std::move(*handle);
    fence = std::move(*value);
    return ExternalFenceResult::Success;
}
}  // namespace

const RuntimeFenceInterop RuntimeFences{GetIdentity, ImportFence, ExportFence};
}  // namespace raynium
