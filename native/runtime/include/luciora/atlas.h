#pragma once

#include <luciora/resources.h>

#ifdef __cplusplus
extern "C" {
#endif

// Borrowed RGBA8 sheet per sprite. Frame offsets and stride are in pixels. Dst includes the padding.
typedef struct luciora_atlas_sprite {
    const void* Pixels;
    uint32_t PixelCount, SrcStridePixels, Frame0OffsetPixels, Frame1OffsetPixels;
    uint32_t DstX, DstY, Width, Height, Padding, Progress;
} luciora_atlas_sprite;

LUCIORA_RUNTIME_API int32_t luciora_texture_blit_atlas(luciora_runtime* runtime, luciora_texture* atlas, uint32_t mip_level, uint32_t clear_first,
                                                       const luciora_atlas_sprite* sprites, uint32_t sprite_count);

#ifdef __cplusplus
}
#endif
