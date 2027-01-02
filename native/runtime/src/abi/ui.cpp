#include <luciora/ui.h>
#include "../frame_session.h"
#include "../runtime_context.h"
#include <cstddef>

static_assert(sizeof(luciora_ui_vertex) == 24 && offsetof(luciora_ui_vertex, X) == 0 && offsetof(luciora_ui_vertex, Y) == 4 &&
              offsetof(luciora_ui_vertex, U) == 8 && offsetof(luciora_ui_vertex, V) == 12 && offsetof(luciora_ui_vertex, Color) == 16 && offsetof(luciora_ui_vertex, Pad) == 20);
static_assert(sizeof(luciora_ui_batch) == 40 && offsetof(luciora_ui_batch, Texture) == 0 && offsetof(luciora_ui_batch, ScissorX) == 8 &&
              offsetof(luciora_ui_batch, ScissorY) == 12 && offsetof(luciora_ui_batch, ScissorW) == 16 && offsetof(luciora_ui_batch, ScissorH) == 20 &&
              offsetof(luciora_ui_batch, FirstQuad) == 24 && offsetof(luciora_ui_batch, QuadCount) == 28 && offsetof(luciora_ui_batch, BlendMode) == 32 &&
              offsetof(luciora_ui_batch, Flags) == 36);
static_assert(sizeof(luciora_ui_frame_desc) == 48 && offsetof(luciora_ui_frame_desc, PanoramaTexture) == 0 && offsetof(luciora_ui_frame_desc, PanoramaSpinDegrees) == 8 &&
              offsetof(luciora_ui_frame_desc, BlurRadius) == 12 && offsetof(luciora_ui_frame_desc, BlurSplitBatch) == 16 && offsetof(luciora_ui_frame_desc, VertexCount) == 20 &&
              offsetof(luciora_ui_frame_desc, Vertices) == 24 && offsetof(luciora_ui_frame_desc, Batches) == 32 && offsetof(luciora_ui_frame_desc, BatchCount) == 40 &&
              offsetof(luciora_ui_frame_desc, Reserved) == 44);

int32_t luciora_frame_submit_ui(luciora_frame* frame, const luciora_ui_frame_desc* desc) {
    if (!frame || !desc) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    try {
        return frame->Session.SubmitUi(*desc);
    } catch (...) {
        return LUCIORA_RUNTIME_ERROR;
    }
}
