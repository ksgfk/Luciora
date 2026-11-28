float4 mcSampleAtlas(Texture2D<float4> atlas, SamplerState sampling, float2 uv,
                     float2 size, float2 pixel, bool rgss) {
    float2 du = ddx(uv), dv = ddy(uv);
    float2 screen = max(sqrt(du * du + dv * dv), 1e-20);
    float2 texel = uv * size, center = round(texel) - 0.5;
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
