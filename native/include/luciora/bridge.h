#pragma once

#include <stdint.h>
#include <stddef.h>
#include <radray/platform.h>

#define LC_ABI_VERSION 1u

#if defined(RADRAY_PLATFORM_WINDOWS)
#if defined(LUCIORA_RUNTIME_EXPORTS)
#define LC_API __declspec(dllexport)
#else
#define LC_API __declspec(dllimport)
#endif
#else
#define LC_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
#define LC_NOEXCEPT noexcept
#define LC_ENUM(name) enum name : uint32_t
#define LC_ALIGN4 alignas(4)
extern "C" {
#else
#define LC_NOEXCEPT
#define LC_ENUM(name)      \
    typedef uint32_t name; \
    enum name
#define LC_ALIGN4 _Alignas(4)
#endif

LC_ENUM(lc_status){
    LC_STATUS_OK = 0,
    LC_STATUS_FAILED = 1,
};

LC_ENUM(lc_backend){
    LC_BACKEND_D3D12 = 1,
    LC_BACKEND_VULKAN = 2,
};

// Enable RadRay RHI validation for this device.
LC_ENUM(lc_runtime_flags){
    LC_RUNTIME_FLAG_VALIDATION = 1u,
};

typedef struct lc_abi_info {
    LC_ALIGN4 uint32_t abi_info_size;
    uint32_t abi_version;
    uint32_t runtime_desc_size;
    uint32_t device_info_size;
} lc_abi_info;

typedef struct lc_runtime_desc {
    LC_ALIGN4 uint32_t struct_size;
    lc_backend backend;
    uint32_t flags;
} lc_runtime_desc;

typedef struct lc_device_info {
    LC_ALIGN4 uint32_t struct_size;
    lc_backend backend;
    char device_name[256];  // NUL-terminated UTF-8.
    uint32_t vendor_id;
    uint32_t direct_queue_count;
    uint32_t max_texture_2d_dimension;
    uint32_t timestamp_queries;  // 0 or 1.
} lc_device_info;

typedef struct lc_runtime lc_runtime;

// Set the first field of every input and output record to its byte size before calling.
LC_API uint32_t lc_get_abi_version(void) LC_NOEXCEPT;
LC_API lc_status lc_query_abi(lc_abi_info* out_info) LC_NOEXCEPT;
// Failure clears *out_runtime. A successful handle must be destroyed once, after all queries finish.
LC_API lc_status lc_create_runtime(const lc_runtime_desc* desc, lc_runtime** out_runtime) LC_NOEXCEPT;
LC_API void lc_destroy_runtime(lc_runtime* runtime) LC_NOEXCEPT;
LC_API lc_status lc_query_device_info(const lc_runtime* runtime, lc_device_info* out_info) LC_NOEXCEPT;

#ifdef __cplusplus
}
#endif

#undef LC_ALIGN4
#undef LC_ENUM
