#include <core/platform.hlsli>
#include "common/mc_screenquad.hlsli"

VK_BINDING(0, 2) cbuffer LightmapInfo : register(b0, space2) {
    float SkyFactor;
    float BlockFactor;
    float NightVisionFactor;
    float DarknessScale;
    float BossOverlayWorldDarkeningFactor;
    float BrightnessFactor;
    float3 BlockLightTint;
    float3 SkyLightColor;
    float3 AmbientColor;
    float3 NightVisionColor;
};

struct LightmapPixel { float4 position : SV_Position; VK_LOCATION(0) float2 uv : TEXCOORD0; };
[shader("vertex")]
LightmapPixel VSMain(uint vertex : SV_VertexID) {
    LightmapPixel output;
    output.uv = mcScreenQuad(vertex, output.position);
    return output;
}

[shader("pixel")]
float4 PSMain(LightmapPixel input) : SV_Target0 {
    float2 level = floor(input.uv * 16) / 15;
    float2 brightness = level / (4 - 3 * level);
    float3 color = max(AmbientColor, NightVisionColor * NightVisionFactor);
    color += SkyLightColor * (brightness.y * SkyFactor);
    float mixFactor = 2 * level.x - 1;
    color += lerp(BlockLightTint, float3(1, 1, 1), 0.9 * mixFactor * mixFactor) * (brightness.x * BlockFactor);
    color = lerp(color, color * float3(0.7, 0.6, 0.6), BossOverlayWorldDarkeningFactor);
    color = saturate(color - DarknessScale);
    float peak = max(color.r, max(color.g, color.b));
    float inverse = 1 - peak;
    float scaled = 1 - inverse * inverse * inverse * inverse;
    return float4(lerp(color, color * (peak > 0 ? scaled / peak : 0), BrightnessFactor), 1);
}
