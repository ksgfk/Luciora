#ifndef LUCIORA_URP_HISTORY_LOOKUP
#define LUCIORA_URP_HISTORY_LOOKUP

// The half-resolution lighting pass shades full-resolution pixel 2i+1.
// At an odd right or bottom edge only one pixel remains, so the last
// two sample centres are separated by one pixel instead of two.
float2 urpHalfLightingIndex(float2 pixel, int2 size) {
    float2 q = (pixel - 1.5) * .5;
    float2 last = (size - 1) / 2;
    q += (size & 1) * max(0, q - (last - 1));
    return clamp(q, 0, last);
}

float urpTent(float2 fraction, int2 corner) {
    float2 w = lerp(1 - fraction, fraction, float2(corner));
    return w.x * w.y;
}

// Reject each tap before filtering. Interpolating a foreground and a
// background depth first can manufacture a perfect but nonexistent hit.
// RGB is premultiplied by surviving coverage, A is the coverage.
float4 urpHistoryRadiance(Texture2D<float4> history, float2 pixel, int2 size, float distance, float tolerance) {
    float2 sampleIndex = clamp(pixel - .5, 0, size - 1);
    int2 base = int2(sampleIndex);
    float4 sum = 0;
    [unroll]
    for (int i = 0; i < 4; ++i) {
        int2 corner = int2(i & 1, i >> 1);
        float4 tap = history.Load(int3(min(size - 1, base + corner), 0));
        float error = abs(tap.a - distance);
        float confidence = 1 - smoothstep(tolerance * .25, tolerance, error);
        sum += float4(tap.rgb, 1) * (urpTent(frac(sampleIndex), corner) * confidence);
    }
    return sum;
}
#endif
