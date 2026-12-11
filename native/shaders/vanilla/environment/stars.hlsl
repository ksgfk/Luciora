#include "common/mc_transforms.hlsli"

[shader("vertex")]
float4 VSMain(float3 position : TEXCOORD0) : SV_Position {
    return mcClipPosition(position);
}

[shader("pixel")]
float4 PSMain() : SV_Target0 {
    return ColorModulator;
}
