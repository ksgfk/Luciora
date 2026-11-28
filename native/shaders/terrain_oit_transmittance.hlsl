#define ALPHA_ONLY
#define ALPHA_CUTOFF 0.1
#define OIT_BOUNDS_INPUT
#include "terrain_common.hlsli"
#include "oit_common.hlsli"
[shader("vertex")]
Pixel VSMain(Vertex input) { return terrainVertex(input); }
[shader("pixel")]
OitCoefficients PSMain(Pixel input) {
    return oitCoefficients(normalizeDepth(int2(input.position.xy), input.position.z), 1 - terrainColor(input).a);
}
