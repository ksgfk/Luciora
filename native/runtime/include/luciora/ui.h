#pragma once

#include <luciora/frame.h>
#include <luciora/resources.h>

#ifdef __cplusplus
extern "C" {
#endif

enum luciora_ui_blend {
    LUCIORA_UI_TRANSLUCENT,
    LUCIORA_UI_MOJANG_LOGO,
    LUCIORA_UI_ADDITIVE,
    LUCIORA_UI_OPAQUE,
    LUCIORA_UI_INVERT
};

enum luciora_ui_flag {
    LUCIORA_UI_REPEAT = 1,
    LUCIORA_UI_LINEAR = 2,
    LUCIORA_UI_GRAYSCALE = 4
};

typedef struct luciora_ui_vertex {
    float X, Y, U, V;
    uint32_t Color, Pad;  // RGBA8, red in the low byte.
} luciora_ui_vertex;

typedef struct luciora_ui_batch {
    luciora_texture_view* Texture;  // Null for untextured quads.
    int32_t ScissorX, ScissorY, ScissorW, ScissorH;
    uint32_t FirstQuad, QuadCount, BlendMode, Flags;
} luciora_ui_batch;

typedef struct luciora_ui_frame_desc {
    luciora_texture* PanoramaTexture;
    float PanoramaSpinDegrees;
    uint32_t BlurRadius, BlurSplitBatch, VertexCount;
    const luciora_ui_vertex* Vertices;
    const luciora_ui_batch* Batches;
    uint32_t BatchCount, Reserved;
} luciora_ui_frame_desc;

// Once per frame. Copies the arrays and retains all referenced resources before returning.
LUCIORA_RUNTIME_API int32_t luciora_frame_submit_ui(luciora_frame* frame, const luciora_ui_frame_desc* desc);

#ifdef __cplusplus
}
#endif
