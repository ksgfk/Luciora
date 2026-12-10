#pragma radray_keyword_group DRAW "VIGNETTE" "OUTLINE" "CROSSHAIR" "FILTER"
#define VIGNETTE 0
#define OUTLINE 1
#define CROSSHAIR 2
#define FILTER 3
#include <core/platform.hlsli>
#if DRAW == FILTER
VK_BINDING(0, 2) Texture2D<float4> Source : register(t0, space2);
#endif
#include "screen.hlsli"

[shader("vertex")]
ScreenPixel VSMain(uint vertex : SV_VertexID) { return screenVertex(vertex); }

[shader("pixel")]
float4 PSMain(ScreenPixel input) : SV_Target0 {
#if DRAW == VIGNETTE
    return float4(0.75, 0.25, 0, 1);
#elif DRAW == OUTLINE
    return float4(0.8, 0.4, 0, 0.5);
#elif DRAW == FILTER
    return float4(1 - Source.Load(int3(int2(input.position.xy), 0)).rgb, 1);
#else
    return 1;
#endif
}
