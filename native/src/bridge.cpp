#include <luciora/bridge.h>

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <mutex>
#include <utility>

#include <luciora/abi/runtime_handle.h>

static_assert(sizeof(lc_status) == 4 && sizeof(lc_backend) == 4 && sizeof(lc_runtime_flags) == 4);
static_assert(sizeof(lc_abi_info) == 16 && alignof(lc_abi_info) == 4);
static_assert(sizeof(lc_runtime_desc) == 12 && alignof(lc_runtime_desc) == 4);
static_assert(sizeof(lc_device_info) == 280 && alignof(lc_device_info) == 4);
static_assert(offsetof(lc_device_info, device_name) == 8 && offsetof(lc_device_info, vendor_id) == 264);

namespace {

std::mutex& LifecycleMutex() {
    static std::mutex mutex;
    return mutex;
}

lc_status Fail(const char* message) noexcept {
    std::fprintf(stderr, "[Luciora] %s\n", message);
    return LC_STATUS_FAILED;
}

}  // namespace

extern "C" {

uint32_t lc_get_abi_version(void) LC_NOEXCEPT {
    return LC_ABI_VERSION;
}

lc_status lc_query_abi(lc_abi_info* out_info) LC_NOEXCEPT {
    if (!out_info || out_info->abi_info_size != sizeof(lc_abi_info)) return Fail("lc_query_abi requires a sized output record");
    *out_info = {sizeof(lc_abi_info), LC_ABI_VERSION, sizeof(lc_runtime_desc), sizeof(lc_device_info)};
    return LC_STATUS_OK;
}

lc_status lc_create_runtime(const lc_runtime_desc* desc, lc_runtime** out_runtime) LC_NOEXCEPT {
    if (!out_runtime) return Fail("lc_create_runtime requires an output pointer");
    *out_runtime = nullptr;
    if (!desc || desc->struct_size != sizeof(lc_runtime_desc)) return Fail("lc_create_runtime requires a sized descriptor");
    if (desc->backend != LC_BACKEND_D3D12 && desc->backend != LC_BACKEND_VULKAN) return Fail("lc_create_runtime received an unknown backend");
    if ((desc->flags & ~static_cast<uint32_t>(LC_RUNTIME_FLAG_VALIDATION)) != 0) return Fail("lc_create_runtime received unknown flags");
    try {
        const std::lock_guard lock(LifecycleMutex());
        auto instance = luciora::Runtime::Create(*desc);
        if (!instance) return LC_STATUS_FAILED;
        *out_runtime = new lc_runtime{std::move(instance)};
        return LC_STATUS_OK;
    } catch (const std::exception& error) {
        return Fail(error.what());
    } catch (...) {
        return Fail("Unexpected exception creating a Luciora runtime");
    }
}

void lc_destroy_runtime(lc_runtime* runtime) LC_NOEXCEPT {
    if (!runtime) return;
    try {
        const std::lock_guard lock(LifecycleMutex());
        delete runtime;
    } catch (...) {
        Fail("Fatal failure destroying a Luciora runtime");
        std::abort();
    }
}

lc_status lc_query_device_info(const lc_runtime* runtime, lc_device_info* out_info) LC_NOEXCEPT {
    if (!runtime || !out_info || out_info->struct_size != sizeof(lc_device_info)) return Fail("lc_query_device_info requires a runtime and sized output record");
    *out_info = runtime->Instance->GetDeviceInfo();
    return LC_STATUS_OK;
}

}  // extern "C"
