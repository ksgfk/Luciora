#pragma radray_keyword_group TRANSFER "COPY" "DECODE" "ENCODE" "DUAL"
#define COPY 0
#define DECODE 1
#define ENCODE 2
#define DUAL 3
#include <core/color.hlsli>
#include <core/platform.hlsli>
#include "screen.hlsli"

VK_BINDING(0, 2) Texture2DArray<float4> SceneColor : register(t0, space2);

[shader("vertex")]
ScreenPixel VSMain(uint vertex : SV_VertexID) {
    return screenVertex(vertex);
}

#if TRANSFER == DUAL
VK_BINDING(1, 2) cbuffer DisplayParameters : register(b1, space2) { float Headroom; };
#endif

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

float4 sdrMirror(float4 scene, uint2 pixel) {
    uint seed = pixel.x * 1664525u + pixel.y * 1013904223u;
    seed = (seed ^ (seed >> 16)) * 2246822519u;
    float dither = (int(seed & 255u) - int((seed >> 16) & 255u)) / (255.0 * 255.0);
    return float4(saturate(linear_to_srgb(displayMap(scene.rgb, 1.0)) + dither), scene.a);
}

struct ResolvedColor {
    float4 mirror : SV_Target0;
#if TRANSFER == DUAL
    float4 world : SV_Target1;
#endif
};
[shader("pixel")]
ResolvedColor PSMain(ScreenPixel input) {
    float4 scene = SceneColor.Load(int4(int2(input.position.xy), 0, 0));
    ResolvedColor output;
#if TRANSFER == DECODE
    output.mirror = float4(srgb_to_linear(scene.rgb), scene.a);
#elif TRANSFER == COPY
    output.mirror = scene;
#else
    output.mirror = sdrMirror(scene, uint2(input.position.xy));
#if TRANSFER == DUAL
    output.world = float4(displayMap(scene.rgb, max(1.0, Headroom)), scene.a);
#endif
#endif
    return output;
}
