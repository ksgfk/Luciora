#include "screen.hlsli"

[shader("vertex")]
ScreenPixel VSMain(uint id : SV_VertexID) { return screenVertex(id); }

[shader("pixel")]
float PSMain() : SV_Depth { return 0.5; }
