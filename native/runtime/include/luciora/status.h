#pragma once

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#ifdef LUCIORA_RUNTIME_EXPORTS
#define LUCIORA_RUNTIME_API __declspec(dllexport)
#else
#define LUCIORA_RUNTIME_API __declspec(dllimport)
#endif
#else
#define LUCIORA_RUNTIME_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

enum luciora_status {
    LUCIORA_RUNTIME_OK = 0,
    LUCIORA_RUNTIME_UNSUPPORTED = 1,
    LUCIORA_RUNTIME_INVALID_ARGUMENT = 2,
    LUCIORA_RUNTIME_TIMEOUT = 3,
    LUCIORA_RUNTIME_DEVICE_LOST = 4,
    LUCIORA_RUNTIME_ERROR = 5
};

#ifdef __cplusplus
}
#endif

// Only the runtime translates the internal result types to C status codes.
#if defined(__cplusplus) && defined(LUCIORA_RUNTIME_EXPORTS)
namespace luciora {
enum class DeviceStatus;
enum class ResourceStatus;
int32_t status(DeviceStatus result) noexcept;
int32_t status(ResourceStatus result) noexcept;
}  // namespace luciora
#endif
