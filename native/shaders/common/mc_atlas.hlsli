#ifdef LUCIORA_URP
#include "common/per_view.hlsli"
#endif
float4 mcSampleAtlasGrad(Texture2D<float4> atlas, SamplerState sampling, float2 uv,
                         float2 pixel, bool rgss, float2 du, float2 dv) {
#ifdef LUCIORA_URP
    // Equivalent to a log2(renderScale) mip bias, also for the explicit RGSS levels.
    float scale = min(1, ViewportRect.x * OutputRect.z);
    du *= scale;
    dv *= scale;
#endif
    float2 screen = sqrt(du * du + dv * dv);
    float2 texel = uv / pixel, center = round(texel) - 0.5;
    float2 offset = saturate((texel - center - 0.5) * pixel / screen + 0.5);
    float4 nearest = atlas.SampleGrad(sampling, (center + offset) * pixel, du, dv);
    if (!rgss) return nearest;
    float minimumPixel = min(pixel.x, pixel.y);
    float lod = max(0, log2(max(1e-20, sqrt(length(du) * length(dv))) / minimumPixel));
    static const float2 offsets[4] = {float2(.125,.375), float2(-.125,-.375), float2(.375,-.125), float2(-.375,.125)};
    float4 low = 0, high = 0;
    for (int i = 0; i < 4; ++i) {
        float2 sampleUV = uv + offsets[i] * pixel;
        low += atlas.SampleLevel(sampling, sampleUV, floor(lod));
        high += atlas.SampleLevel(sampling, sampleUV, floor(lod) + 1);
    }
    return lerp(nearest, lerp(low, high, frac(lod)) * .25, smoothstep(minimumPixel, 2 * minimumPixel, max(screen.x, screen.y)));
}

float4 mcSampleAtlas(Texture2D<float4> atlas, SamplerState sampling, float2 uv,
                     float2 pixel, bool rgss) {
    return mcSampleAtlasGrad(atlas, sampling, uv, pixel, rgss, ddx_fine(uv), ddy_fine(uv));
}
