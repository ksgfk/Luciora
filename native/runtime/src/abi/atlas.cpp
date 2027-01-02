#include <luciora/atlas.h>
#include "../features/atlas_blitter.h"
#include "../resource_handles.h"
#include "../runtime_context.h"
#include <cstddef>

static_assert(sizeof(luciora_atlas_sprite) == 48 && offsetof(luciora_atlas_sprite, Pixels) == 0 && offsetof(luciora_atlas_sprite, PixelCount) == 8 &&
              offsetof(luciora_atlas_sprite, SrcStridePixels) == 12 && offsetof(luciora_atlas_sprite, Frame0OffsetPixels) == 16 &&
              offsetof(luciora_atlas_sprite, Frame1OffsetPixels) == 20 && offsetof(luciora_atlas_sprite, DstX) == 24 && offsetof(luciora_atlas_sprite, DstY) == 28 &&
              offsetof(luciora_atlas_sprite, Width) == 32 && offsetof(luciora_atlas_sprite, Height) == 36 && offsetof(luciora_atlas_sprite, Padding) == 40 &&
              offsetof(luciora_atlas_sprite, Progress) == 44);

int32_t luciora_texture_blit_atlas(luciora_runtime* runtime, luciora_texture* texture, uint32_t mip, uint32_t clear, const luciora_atlas_sprite* sprites, uint32_t count) {
    auto* t = luciora::record(texture);
    if (!runtime || !t || !t->Open || &t->Owner != runtime->Resources.get() || clear > 1 || (count && !sprites)) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    return luciora::status(runtime->Atlas->Queue(*runtime->Scheduler, *t, mip, clear != 0, {sprites, count}));
}
