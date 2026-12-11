#pragma radray_keyword_group TRANSFER "COPY" "DECODE" "ENCODE" "DUAL"
#define COPY 0
#define DECODE 1
#define ENCODE 2
#define DUAL 3
#include <core/color.hlsli>
#include <core/platform.hlsli>
#include "screen.hlsli"

VK_BINDING(0, 2) Texture2DArray<float4> SceneColor : register(t0, space2);
VK_BINDING(1, 2) SamplerState LinearClampSampler : register(s1, space2);
struct TransferParameters {
    float2 invTargetSize;
    float exposure;
    float headroom;
    uint tonemap;
    uint3 padding;
};
VK_PUSH_CONSTANT ConstantBuffer<TransferParameters> Transfer : register(b0);

[shader("vertex")]
ScreenPixel VSMain(uint vertex : SV_VertexID) {
    return screenVertex(vertex);
}

float3 displayMap(float3 scene, float limit) {
    scene = max(scene, 0.0);
    float peak = max(scene.r, max(scene.g, scene.b));
    // SDR needs a short shoulder below reference white to retain highlight detail.
    float knee = min(1.0, 0.8 * limit);
    if (peak <= knee) return scene;
    float width = limit - knee;
    float t = (peak - knee) / width;
    float mapped = knee + width * t / (1.0 + t);
    float3 hue = scene / peak;
    return mapped * lerp(hue, 1.0, 0.12 * saturate((peak - 1.0) / max(peak, 1.0)));
}

// AgX inset and outset operate on linear Rec.709. Undo the display power before sRGB encoding.
float3 agx(float3 color) {
    const float3x3 inset = float3x3(0.842479, 0.0784336, 0.0792237,
                                    0.0423282, 0.878469, 0.0791661,
                                    0.0423757, 0.0784336, 0.879142);
    const float3x3 outset = float3x3(1.19688, -0.0980209, -0.0990297,
                                     -0.0528969, 1.1519, -0.0989612,
                                     -0.0529716, -0.0980435, 1.15107);
    float3 x = saturate((log2(max(mul(inset, max(color, 0.0)), 1e-7)) + 12.47393) / 16.5);
    float3 x2 = x * x;
    float3 x4 = x2 * x2;
    float3 contrast = 15.5 * x4 * x2 - 40.14 * x4 * x + 31.96 * x4 - 6.868 * x2 * x
                      + 0.4298 * x2 + 0.1191 * x - 0.00232;
    return pow(saturate(mul(outset, contrast)), 2.2);
}

float3 mapToSdr(float3 scene) {
    if (Transfer.tonemap == 0) return agx(scene);
    if (Transfer.tonemap == 1) {
        float3 x = max(0.0, scene);
        return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
    }
    return displayMap(scene, 1.0);
}

float4 sdrMirror(float4 scene, uint2 pixel) {
    uint seed = pixel.x * 1664525u + pixel.y * 1013904223u;
    seed = (seed ^ (seed >> 16)) * 2246822519u;
    float dither = (int(seed & 255u) - int((seed >> 16) & 255u)) / (255.0 * 255.0);
    return float4(saturate(linear_to_srgb(mapToSdr(scene.rgb)) + dither), scene.a);
}

struct ResolvedColor {
    float4 mirror : SV_Target0;
#if TRANSFER == DUAL
    float4 world : SV_Target1;
#endif
};
[shader("pixel")]
ResolvedColor PSMain(ScreenPixel input) {
    float4 scene = SceneColor.SampleLevel(LinearClampSampler, float3(input.position.xy * Transfer.invTargetSize, 0), 0);
    ResolvedColor output;
#if TRANSFER == DECODE
    output.mirror = float4(srgb_to_linear(scene.rgb), scene.a);
#elif TRANSFER == COPY
    output.mirror = scene;
#else
    scene.rgb = clamp(scene.rgb * Transfer.exposure, -65504.0, 65504.0);
    output.mirror = sdrMirror(scene, uint2(input.position.xy));
#if TRANSFER == DUAL
    output.world = float4(displayMap(scene.rgb, max(1.0, Transfer.headroom)), scene.a);
#endif
#endif
    return output;
}
