#pragma once

#include <luciora/core.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct luciora_texture luciora_texture;
typedef struct luciora_texture_view luciora_texture_view;

enum luciora_texture_format {
    LUCIORA_FORMAT_RGBA8_UNORM = 0,
    LUCIORA_FORMAT_R8_UNORM = 1
};

enum luciora_texture_flag {
    LUCIORA_TEXTURE_CUBE = 1u << 0,
    LUCIORA_TEXTURE_ATLAS = 1u << 1
};

typedef struct luciora_texture_desc {
    uint32_t Width, Height, ArrayLayers, MipLevels, Format, Flags;
} luciora_texture_desc;

// A cube is six 2D images. Ranges use absolute layers; sampling a multi-face view selects its first layer.
typedef struct luciora_texture_view_desc {
    uint32_t BaseMipLevel, MipLevelCount, BaseArrayLayer, ArrayLayerCount;
} luciora_texture_view_desc;

typedef struct luciora_texture_region {
    uint32_t MipLevel, ArrayLayer, X, Y, Width, Height;
} luciora_texture_region;

// Textures includes storage retained by views and pending snapshots. Staging peaks refer to a single frame slot.
typedef struct luciora_resource_stats {
    uint64_t Textures, Views, PendingUploads, PendingBytes;
    uint64_t RecordedUploads, DroppedUploads, AutomaticFlushes, PeakStagingBytes, PeakStagingCapacity;
} luciora_resource_stats;

// Main thread only. Handles belong to one runtime. Release each exactly once; destroy invalidates all remaining handles.
// A view retains its texture independently. Upload snapshots the source before returning. Flush may wait for slot reuse.
LUCIORA_RUNTIME_API int32_t luciora_texture_create(luciora_runtime* runtime, const luciora_texture_desc* desc, luciora_texture** out_texture);
LUCIORA_RUNTIME_API void luciora_texture_release(luciora_texture* texture);
LUCIORA_RUNTIME_API int32_t luciora_texture_upload(luciora_runtime* runtime, luciora_texture* texture, const luciora_texture_region* region,
                                                   const void* src_data, size_t src_bytes, uint32_t src_row_pitch);
LUCIORA_RUNTIME_API int32_t luciora_texture_view_create(luciora_runtime* runtime, luciora_texture* texture, const luciora_texture_view_desc* desc,
                                                        luciora_texture_view** out_view);
LUCIORA_RUNTIME_API void luciora_texture_view_release(luciora_texture_view* view);
LUCIORA_RUNTIME_API int32_t luciora_runtime_flush_uploads(luciora_runtime* runtime);
LUCIORA_RUNTIME_API int32_t luciora_runtime_resource_stats(luciora_runtime* runtime, luciora_resource_stats* out_stats);
// Validation only. Synchronous, tightly packed read from a separate graph. Mip/layer are absolute within the texture.
LUCIORA_RUNTIME_API int32_t luciora_texture_view_readback(luciora_runtime* runtime, luciora_texture_view* view, const luciora_texture_region* region,
                                                          void* dst_data, size_t dst_bytes);

#ifdef __cplusplus
}
#endif
