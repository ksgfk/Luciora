#include <luciora/frame.h>
#include "../frame_session.h"
#include "../runtime_context.h"
#include <cstddef>

static_assert(sizeof(luciora_present_desc) == 32 && offsetof(luciora_present_desc, Height) == 4 && offsetof(luciora_present_desc, ClearColor) == 8 &&
              offsetof(luciora_present_desc, Flags) == 24 && offsetof(luciora_present_desc, Reserved) == 28);
static_assert(sizeof(luciora_present_result) == 8 && offsetof(luciora_present_result, ReflexFallback) == 4);

int32_t luciora_frame_begin(luciora_surface* surface, const luciora_pacing_desc* pacing, luciora_frame** out_frame, uint64_t* out_frame_id, uint32_t* out_paced) {
    if (out_frame) *out_frame = nullptr;
    if (out_frame_id) *out_frame_id = 0;
    if (out_paced) *out_paced = 0;
    if (!surface || !pacing || !out_frame || !out_frame_id || !out_paced) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    auto result = surface->Frame.Session.Begin(surface->Session, *pacing, *out_frame_id, *out_paced);
    if (result == LUCIORA_RUNTIME_OK || result == LUCIORA_RUNTIME_TIMEOUT) *out_frame = &surface->Frame;
    return result;
}

void luciora_frame_cancel(luciora_frame* frame) {
    if (frame) frame->Session.Cancel();
}

int32_t luciora_frame_submit(luciora_frame* frame, const luciora_present_desc* present, luciora_present_result* out_result) {
    if (out_result) *out_result = {};
    if (!frame) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    return frame->Session.Submit(frame->Scheduler, present, out_result);
}
