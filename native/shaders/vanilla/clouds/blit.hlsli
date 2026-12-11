#include <core/platform.hlsli>
#define FORWARD 0
#define BOUNDS 1
#define TRANSMITTANCE 2
#define ACCUMULATE 3
#define MC_UNFOGGED
#define MC_PIXEL_FOG_DISTANCE
#include "common/mc_fog_oit.hlsli"
#include "common/mc_screenquad.hlsli"
VK_BINDING(5, 2) Texture2D<float4> InSampler : register(t5, space2);
VK_BINDING(6, 2) Texture2D<float> InDepthSampler : register(t6, space2);

[shader("vertex")]
Pixel VSMain(uint vertex : SV_VertexID) {
    Pixel output = (Pixel)0;
    output.uv = mcScreenQuad(vertex, output.position);
    return output;
}

struct CloudResult {
    float4 color : SV_Target0;
#if PHASE == TRANSMITTANCE
    float4 high : SV_Target1;
#endif
    float depth : SV_Depth;
};

[shader("pixel")]
CloudResult PSMain(Pixel input) {
#ifdef LUCIORA_URP
    int3 pixel = int3(input.position.xy * ViewportRect.zw * OutputRect.xy, 0);
#else
    int3 pixel = int3(input.position.xy, 0);
#endif
    float4 color = InSampler.Load(pixel);
    if (color.a <= 0) discard;
    color.rgb /= color.a;
    color = mcWorldColor(color);
    CloudResult output;
    output.depth = InDepthSampler.Load(pixel);
    input.position.z = output.depth;
#if PHASE == TRANSMITTANCE
    OitBins bins = mcFoggedFragment(input, color);
    output.color = bins.low;
    output.high = bins.high;
#else
    output.color = mcFoggedFragment(input, color);
#endif
    return output;
}
