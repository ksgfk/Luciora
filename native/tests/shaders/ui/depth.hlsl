#include "screen.hlsli"

[shader("vertex")]
ScreenPixel VSMain(uint id : SV_VertexID) { return screenVertex(id); }

[shader("pixel")]
float PSMain(ScreenPixel pixel) : SV_Depth {
    uint2 p = uint2(pixel.position.xy);
    if (all(p == uint2(10, 3))) return 0;
    if (all(p == uint2(12, 6))) return .9;
    if (all(p == uint2(6, 3))) return .8;
    return .5;
}
