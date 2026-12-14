#include <core/platform.hlsli>
#include "screen.hlsli"
#include "urp/filter_depth.hlsli"

struct Layer {
    float4 position : SV_Position;
    VK_LOCATION(0) nointerpolation uint index : TEXCOORD0;
};

[shader("vertex")]
Layer VSMain(uint id : SV_VertexID, uint instance : SV_InstanceID) {
    Layer value;
    value.position = screenVertex(id).position;
    value.index = instance;
    return value;
}

[shader("pixel")]
OpticalMoments PSMain(Layer pixel) {
    uint2 cell = uint2(pixel.position.xy);
    // Independent POM fixture in row two. An isolated full-height
    // texel between low columns must survive arbitrarily oblique rays.
    if (cell.y == 2) return urpFilterMoments(0, cell.x == 2 ? 1 : cell.x == 1 ? 0 : .25);
    // Pairs in both draw orders, then an empty and a single-layer texel.
    bool first = pixel.index == uint(cell.x == 1);
    // The last pair in row one also supplies a depth step to the history filter test.
    if (cell.x == 2 && cell.y == 1 && first) return urpFilterMoments(float3(0, 1, 0), 8);
    if (cell.x == 2 || (cell.x == 3 && !first)) discard;
    float shift = cell.y == 0 ? -24 : 24;
    if (first) return urpFilterMoments(float3(.125, 1, .5), shift + 8);
    return urpFilterMoments(float3(1.5, .25, .75), shift - 4);
}
