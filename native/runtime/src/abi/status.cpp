#include <luciora/status.h>
#include <luciora/core/device_context.h>
#include <luciora/resources/resource_warehouse.h>

namespace luciora {
int32_t status(DeviceStatus result) noexcept {
    switch (result) {
        case DeviceStatus::Ok: return LUCIORA_RUNTIME_OK;
        case DeviceStatus::Unsupported: return LUCIORA_RUNTIME_UNSUPPORTED;
        case DeviceStatus::Invalid: return LUCIORA_RUNTIME_INVALID_ARGUMENT;
        case DeviceStatus::Timeout: return LUCIORA_RUNTIME_TIMEOUT;
        case DeviceStatus::Lost: return LUCIORA_RUNTIME_DEVICE_LOST;
        case DeviceStatus::Error: return LUCIORA_RUNTIME_ERROR;
    }
    return LUCIORA_RUNTIME_ERROR;
}

int32_t status(ResourceStatus result) noexcept {
    switch (result) {
        case ResourceStatus::Ok: return LUCIORA_RUNTIME_OK;
        case ResourceStatus::Unsupported: return LUCIORA_RUNTIME_UNSUPPORTED;
        case ResourceStatus::Invalid: return LUCIORA_RUNTIME_INVALID_ARGUMENT;
        case ResourceStatus::Lost: return LUCIORA_RUNTIME_DEVICE_LOST;
        case ResourceStatus::Error: return LUCIORA_RUNTIME_ERROR;
    }
    return LUCIORA_RUNTIME_ERROR;
}
}  // namespace luciora
