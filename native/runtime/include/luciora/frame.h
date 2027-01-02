#pragma once

#include <luciora/surface.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct luciora_frame luciora_frame;

enum luciora_frame_flag {
    LUCIORA_FRAME_FORCE_RECREATE = 1u << 0
};

typedef struct luciora_present_desc {
    uint32_t Width, Height;
    float ClearColor[4];
    uint32_t Flags, Reserved;
} luciora_present_desc;

typedef struct luciora_present_result {
    uint32_t Presented, ReflexFallback;
} luciora_present_result;

// One open frame per surface. OK and TIMEOUT return a frame; finish it by submit or cancel.
// Disabled Reflex with zero wait budget requests an unpaced redraw (frame id zero).
// Submit consumes the handle even on error. Hiding/destroying the surface cancels it.
LUCIORA_RUNTIME_API int32_t luciora_frame_begin(luciora_surface* surface, const luciora_pacing_desc* pacing,
                                                luciora_frame** out_frame, uint64_t* out_frame_id, uint32_t* out_paced);
LUCIORA_RUNTIME_API void luciora_frame_cancel(luciora_frame* frame);
LUCIORA_RUNTIME_API int32_t luciora_frame_submit(luciora_frame* frame, const luciora_present_desc* present, luciora_present_result* out_result);

#ifdef __cplusplus
}
#endif
