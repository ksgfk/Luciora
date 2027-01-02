#include <luciora/core.h>
#include "../runtime_context.h"
#include <bit>
#include <cstddef>

static_assert(sizeof(luciora_runtime_desc) == 16 && offsetof(luciora_runtime_desc, Flags) == 8 && offsetof(luciora_runtime_desc, Backend) == 12);
static_assert(sizeof(luciora_device_info) == 432 && offsetof(luciora_device_info, DriverVersion) == 256 &&
              offsetof(luciora_device_info, MaxBufferSize) == 384 && offsetof(luciora_device_info, VendorId) == 400 &&
              offsetof(luciora_device_info, LowLatencySupported) == 424);

int32_t luciora_runtime_create(const luciora_runtime_desc* desc, luciora_runtime** out_runtime, luciora_device_info* out_info) {
    constexpr uint32_t kRuntimeFlags = LUCIORA_RUNTIME_VALIDATION | LUCIORA_RUNTIME_PCL_STATS;
    if (!out_runtime) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    *out_runtime = nullptr;
    if (!desc || !out_info || (desc->Flags & ~kRuntimeFlags)) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    *out_info = {};
    if (desc->Backend != LUCIORA_BACKEND_VULKAN && desc->Backend != LUCIORA_BACKEND_D3D12) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    try {
        auto ctx = std::make_unique<luciora_runtime>();
        auto result = ctx->Initialize(*desc);
        if (result != luciora::DeviceStatus::Ok) return luciora::status(result);
        *out_info = std::bit_cast<luciora_device_info>(ctx->Core.Info());
        *out_runtime = ctx.release();
        return LUCIORA_RUNTIME_OK;
    } catch (...) {
        return LUCIORA_RUNTIME_ERROR;
    }
}

void luciora_runtime_destroy(luciora_runtime* runtime) { delete runtime; }
