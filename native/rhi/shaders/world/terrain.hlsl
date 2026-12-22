#include "world/terrain.hlsli"

[shader("vertex")]
Vertex VSMain(uint vertex : SV_VertexID,
    VK_LOCATION(0) int3 origin : TEXCOORD0,
    VK_LOCATION(1) float visibility : TEXCOORD1,
    VK_LOCATION(2) uint4 offsets : TEXCOORD2
#if COMPACT
    , VK_LOCATION(3) uint4 tagOrPage : TEXCOORD3
    , VK_LOCATION(4) uint2 packed : TEXCOORD4
    , VK_LOCATION(5) float4 color : TEXCOORD5
    , VK_LOCATION(6) uint2 tex : TEXCOORD6
    , VK_LOCATION(7) uint4 data : TEXCOORD7
#endif
) {
#include "world/vertex.hlsli"
}

[shader("pixel")]
float4 PSMain(Vertex input) : SV_Target0 {
    float2 uv = input.uv;
    float2 du = ddx_fine(uv), dv = ddy_fine(uv);
    float2 size = max(sqrt(du * du + dv * dv), 1e-12);
    float2 texel = uv / Pixel;
    float2 center = round(texel) - 0.5;
    float2 delta = saturate((texel - center - 0.5) * Pixel / size + 0.5);
    float4 result = Atlas.SampleGrad(AtlasSampler, (center + delta) * Pixel, du, dv) * input.color;
#if ALPHA_CUTOUT
    clip(result.a - Cutoff);
#endif
    float2 fog = saturate((input.distance - FogDistances.xz) / max(0.00001, FogDistances.yw - FogDistances.xz));
    result.rgb = lerp(FogColor.rgb, result.rgb, (1 - max(fog.x, fog.y)) * input.visibility);
    return result;
}
