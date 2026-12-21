#include "world/terrain.hlsli"

[shader("vertex")]
Vertex VSMain(uint vertex : SV_VertexID,
    VK_LOCATION(0) int3 origin : TEXCOORD0,
    VK_LOCATION(2) uint4 offsets : TEXCOORD2
#if COMPACT
    , VK_LOCATION(3) uint4 tagOrPage : TEXCOORD3
    , VK_LOCATION(4) uint2 packed : TEXCOORD4
#endif
) {
#include "world/vertex.hlsli"
}

[shader("pixel")]
void PSMain() {}
