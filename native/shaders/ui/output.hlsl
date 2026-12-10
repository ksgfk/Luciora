#include <core/platform.hlsli>
#include <core/color.hlsli>
#include "screen.hlsli"

VK_BINDING(0, 2) Texture2D<float4> SceneColor : register(t0, space2);
#ifdef LUCIORA_HDR_LAYERS
VK_BINDING(2, 2) Texture2D<float4> UiLayer : register(t2, space2);
#endif
VK_BINDING(1, 2) cbuffer OutputParameters : register(b1, space2) {
    int4 OutputRegion;
    int4 OutputSizes;
    float4 Brightness;
};

[shader("vertex")]
ScreenPixel VSMain(uint vertex : SV_VertexID) {
    return screenVertex(vertex);
}

[shader("pixel")]
float4 PSMain(ScreenPixel input) : SV_Target0 {
    int2 pixel = int2(input.position.xy);
    if (OutputSizes.x > 0 && any(OutputSizes.xy != OutputSizes.zw))
        pixel = clamp((pixel * OutputSizes.xy) / OutputSizes.zw, int2(0, 0), OutputSizes.xy - 1);
    if (OutputRegion.x > 0) pixel.y = (OutputSizes.y > 0 ? OutputSizes.y : OutputRegion.x) - 1 - pixel.y;
    float4 color = SceneColor.Load(int3(pixel, 0));
#ifdef LUCIORA_CROSSHAIR
    float coverage = UiLayer.Load(int3(pixel, 0)).a;
    if (coverage == 0) discard;
    return float4(color.rgb * coverage, coverage);
#endif
    if (OutputRegion.z == 0 && OutputRegion.y == 0) return color;
    float3 scRGB = (OutputRegion.y != 0 ? color.rgb : extended_srgb_to_linear(color.rgb)) * asfloat(OutputRegion.w);
#ifdef LUCIORA_HDR_LAYERS
    float4 ui = UiLayer.Load(int3(pixel, 0));
    float norm = max(ui.a, max(ui.r, max(ui.g, ui.b)));
    float3 light = norm > 0.0001 ? srgb_to_linear(ui.rgb / norm) * norm : 0;
    scRGB = scRGB * (1 - ui.a) + light * Brightness.x;
#endif
    if (OutputRegion.z == 0) return float4(extended_linear_to_srgb(scRGB), 1);
    if (OutputRegion.z == 1) return float4(scRGB, 1);

    // Rec.709 to Rec.2020, then ST 2084. One scRGB unit is 80 cd/m².
    const float3x3 to2020 = float3x3(0.627404, 0.329283, 0.043313,
                                      0.069097, 0.919540, 0.011362,
                                      0.016392, 0.088013, 0.895595);
    float3 p = pow(saturate(mul(to2020, scRGB) * (80.0 / 10000.0)), 2610.0 / 16384.0);
    float3 pq = pow((3424.0 / 4096.0 + (2413.0 / 128.0) * p) / (1.0 + (2392.0 / 128.0) * p), 2523.0 / 32.0);
    uint seed = uint(pixel.x) * 1664525u + uint(pixel.y) * 1013904223u;
    seed ^= seed >> 16;
    seed *= 2246822519u;
    float dither = (int(seed & 1023u) - int((seed >> 16) & 1023u)) / (1023.0 * 1023.0);
    return float4(saturate(pq + dither), 1);
}
