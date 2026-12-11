#include <core/pixel_local.hlsli>
#include "screen.hlsli"

[shader("vertex")]
ScreenPixel VSMain(uint id : SV_VertexID) {
    return screenVertex(id);
}
#define LC_OIT_REGISTER(reg) reg, space1
