#include <core/platform.hlsli>
#include "common/mc_transforms.hlsli"
VK_BINDING(2, 2) TextureCube<float4> Sampler0 : register(t2, space2);
VK_BINDING(3, 2) SamplerState Sampler0State : register(s3, space2);
struct PanoramaPixel { float4 position : SV_Position; VK_LOCATION(0) float3 direction : TEXCOORD0; };

[shader("vertex")]
PanoramaPixel VSMain(VK_LOCATION(0) float3 position : TEXCOORD0) {
    PanoramaPixel output;
    output.position = mcClipPosition(position);
    output.direction = position;
    return output;
}

[shader("pixel")]
float4 PSMain(PanoramaPixel input) : SV_Target0 {
    return Sampler0.Sample(Sampler0State, input.direction);
}
