#include <core/platform.hlsli>
#include "screen.hlsli"

VK_BINDING(1, 2) cbuffer Parameters : register(b1, space2) {
    float4 Value;
};

[shader("vertex")]
ScreenPixel VSMain(uint id : SV_VertexID) { return screenVertex(id); }

struct Outputs {
    float4 first : SV_Target0;
    float4 second : SV_Target1;
    float depth : SV_Depth;
};

[shader("pixel")]
Outputs PSMain() {
    Outputs result;
    result.depth = 0.5;
    result.first = Value;
    result.second = Value.wzyx;
    return result;
}
