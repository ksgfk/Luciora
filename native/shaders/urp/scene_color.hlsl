#pragma radray_keyword_group TRANSFER "COPY" "DECODE" "ENCODE" "DUAL" "ADAPTIVE" "ADAPTIVE_DUAL"
#define COPY 0
#define DECODE 1
#define ENCODE 2
#define DUAL 3
#define ADAPTIVE 4
#define ADAPTIVE_DUAL 5
#include <core/color.hlsli>
#include <core/platform.hlsli>
#include "screen.hlsli"
#include "urp/noise.hlsli"

#if TRANSFER == ADAPTIVE || TRANSFER == ADAPTIVE_DUAL
VK_BINDING(2, 2) Texture2D<float> Exposure : register(t2, space2);
#endif

VK_BINDING(0, 2) Texture2DArray<float4> SceneColor : register(t0, space2);
VK_BINDING(1, 2) SamplerState LinearClampSampler : register(s1, space2);
struct TransferParameters {
    float2 invTargetSize;
    float exposure;
    float headroom;
    uint tonemap;
    uint graded;
    uint antiAliasing;
    uint diagnostic;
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
    if (Transfer.tonemap == 0) {
        float3 film = agx(scene);
        if (Transfer.graded == 0) return film;
        // Retain the authored chroma in midtones without tinting specular whites.
        const float3 luma = float3(.2126, .7152, .0722);
        float3 positive = max(0, scene);
        float value = dot(film, luma);
        float3 hue = positive / max(.0001, dot(positive, luma));
        float3 chroma = value * (hue - 1);
        float headroom = (1 - value) / max(.0001, max(chroma.r, max(chroma.g, chroma.b)));
        float3 colored = value + min(1, headroom) * chroma;
        return pow(saturate(lerp(film, colored, .72)), 1.12);
    }
    if (Transfer.tonemap == 1) {
        float3 x = max(0.0, scene);
        return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
    }
    return displayMap(scene, 1.0);
}

// Extend the graded reference image with scene-linear highlight energy.
// The excess starts with zero slope at paper white. Its rational shoulder
// is bounded by display headroom, so neither dim colours nor UI white move.
float3 mapToHdr(float3 scene, float3 reference) {
    float limit = max(1.0, Transfer.headroom);
    if (Transfer.graded == 0 || Transfer.tonemap == 2) return displayMap(scene, limit);
    float3 positive = max(0, scene);
    float peak = max(positive.r, max(positive.g, positive.b));
    if (peak <= 1 || limit <= 1) return reference;
    float extra = (peak - 1) * (1 - rcp(peak));
    float shoulder = limit - 1;
    return reference + (positive / peak) * (shoulder * extra / (shoulder + extra));
}

float3 sampleScene(float2 uv) {
    return SceneColor.SampleLevel(LinearClampSampler, float3(uv, 0), 0).rgb;
}

float perceptualLuma(float3 color) {
    float y = max(0, dot(color, float3(.2126, .7152, .0722)));
    return sqrt(y / (.6 + y));
}

// Follow the local edge tangent in HDR. Reject taps outside its luminance envelope to protect thin foliage.
float3 smoothEdges(float2 uv, float3 center) {
    uint w, h, layers;
    SceneColor.GetDimensions(w, h, layers);
    float2 texel = 1.0 / float2(w, h);
    float y = perceptualLuma(center);
    float nw = perceptualLuma(sampleScene(uv - texel));
    float ne = perceptualLuma(sampleScene(uv + float2(texel.x, -texel.y)));
    float sw = perceptualLuma(sampleScene(uv + float2(-texel.x, texel.y)));
    float se = perceptualLuma(sampleScene(uv + texel));
    float lo = min(y, min(min(nw, ne), min(sw, se)));
    float hi = max(y, max(max(nw, ne), max(sw, se)));
    float contrast = hi - lo;
    if (contrast < max(.045, hi * .108)) return center;
    float2 dir = float2((sw + se) - (nw + ne), (nw + sw) - (ne + se));
    float bias = max(.012, (nw + ne + sw + se) * .025);
    float2 stepUV = clamp(dir / (min(abs(dir.x), abs(dir.y)) + bias), -6, 6) * texel;
    float3 inner = .5 * (sampleScene(uv - stepUV / 6) + sampleScene(uv + stepUV / 6));
    float3 outer = .5 * inner + .25 * (sampleScene(uv - stepUV / 2) + sampleScene(uv + stepUV / 2));
    float luma = perceptualLuma(outer);
    return lerp(center, luma < lo || luma > hi ? inner : outer, smoothstep(.045, .18, contrast) * .84);
}

struct ResolvedColor {
    float4 mirror : SV_Target0;
#if TRANSFER == DUAL || TRANSFER == ADAPTIVE_DUAL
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
    if (Transfer.diagnostic != 0) {
        output.mirror = float4(linear_to_srgb(saturate(scene.rgb)), 1);
#if TRANSFER == DUAL || TRANSFER == ADAPTIVE_DUAL
        output.world = float4(scene.rgb, 1);
#endif
        return output;
    }
    if (Transfer.antiAliasing != 0)
        scene.rgb = smoothEdges(input.position.xy * Transfer.invTargetSize, scene.rgb);
    float scale = Transfer.exposure;
#if TRANSFER == ADAPTIVE || TRANSFER == ADAPTIVE_DUAL
    scale *= exp2(Exposure.Load(0));
#endif
    scene.rgb = clamp(scene.rgb * scale, -65504.0, 65504.0);
    float3 reference = mapToSdr(scene.rgb);
    uint2 pixel = uint2(input.position.xy);
    float dither = (urpBlueNoise(pixel, 0) - urpBlueNoise(pixel.yx + 7, 0)) / 255;
    output.mirror = float4(saturate(linear_to_srgb(reference) + dither), scene.a);
#if TRANSFER == DUAL || TRANSFER == ADAPTIVE_DUAL
    output.world = float4(mapToHdr(scene.rgb, reference), scene.a);
#endif
#endif
    return output;
}
