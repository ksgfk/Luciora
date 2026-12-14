#include "common/per_view.hlsli"
#include "screen.hlsli"

[shader("vertex")]
ScreenPixel VSMain(uint id : SV_VertexID) { return screenVertex(id); }

[shader("pixel")]
float PSMain(ScreenPixel pixel) : SV_Depth {
    float2 ndc = 2 * pixel.position.xy * ViewportRect.zw - 1;
    // The middle strips contain y = -2 and y = x / 8 - 2.
    // The outer strips contain a foreground wall and empty sky.
    if (ndc.x < -.5 && ndc.x > -.65) return pixel.position.y < 80 ? .07 : 0;
    float depth = .5 * (.125 * max(ndc.x, 0) - ndc.y);
    return ndc.x < -.5 ? .6 : ndc.x > .5 ? 0 : max(0, depth);
}
