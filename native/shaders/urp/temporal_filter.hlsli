#ifndef LUCIORA_URP_TEMPORAL_FILTER
#define LUCIORA_URP_TEMPORAL_FILTER
#include "urp/reactive.hlsli"

float4 urpCatmullWeights(float f) {
    float f2 = f * f, f3 = f2 * f;
    return float4(f2 - .5 * (f + f3), 1 - 2.5 * f2 + 1.5 * f3, .5 * f + 2 * f2 - 1.5 * f3, .5 * (f3 - f2));
}

float urpDepthAgreement(float distance, float expected) {
    float error = abs(distance - expected) / (.035 + .012 * expected);
    return 1 - smoothstep(.95, 2.8, error);
}

// A mixed-coverage pixel moves with its silhouette. The two surfaces
// still own distinct history depths. Accept neither a disoccluded third
// surface nor a velocity borrowed from an invalid or reactive neighbour.
float4 urpEdgeMotion(float4 center, float4 front, float4 back, float position, float edge) {
    bool behind = position > .5;
    float alternate = behind ? front.z : back.z;
    float layer = 1 - smoothstep(.08, .25, min(position, 1 - position));
    float weight = edge * layer * saturate(1 - max(front.w, back.w));
    if (min(front.z, back.z) <= 0) weight = 0;
    return float4(lerp(center.xy, front.xy, weight), alternate, weight);
}

float urpSurfaceHistory(float z, float2 surfaces, float coverage) {
    return max(urpDepthAgreement(z, surfaces.x), coverage * urpDepthAgreement(z, surfaces.y));
}

// Validate depth before mixing samples. Fill each rejected Catmull-Rom
// tap with the positive reconstruction of the surviving centre taps.
// This preserves a constant signal without normalizing by a signed sum.
// W is the fraction of the bilinear footprint that belongs to the receiver.
float4 urpTemporalFootprint(Texture2D<float4> history, float2 pixel, int2 size, float2 surfaces, float coverage) {
    float2 p = clamp(pixel - .5, 0, size - 1);
    int2 base = int2(p);
    float2 f = p - base;
    float4 kx = urpCatmullWeights(f.x), ky = urpCatmullWeights(f.y);
    float4 tent = 0, cubic = 0;
    // Each outer lobe must remain connected to its inner tap. Identical
    // background depths on opposite sides of a foreground edge are not
    // evidence that the signal is continuous across it.
    float4 support = 0;
    [unroll]
    for (int ring = 0; ring < 4; ++ring) {
        int2 radius = int2(ring & 1, ring >> 1);
        [unroll]
        for (int i = 0; i < 4; ++i) {
            int2 corner = int2(i & 1, i >> 1);
            int2 offset = corner + (corner * 2 - 1) * radius;
            int2 texel = clamp(base + offset, 0, size - 1);
            float4 tap = history.Load(int3(texel, 0));
            float keep = urpSurfaceHistory(tap.a, surfaces, coverage);
            if (ring == 0) support[i] = keep;
            float4 value = float4(urpEncodeTemporal(tap.rgb), 1) * min(keep, support[i]);
            cubic += value * (kx[offset.x + 1] * ky[offset.y + 1]);
            if (ring == 0) {
                float2 w = lerp(1 - f, f, float2(corner));
                tent += value * (w.x * w.y);
            }
        }
    }
    if (tent.w <= 0) return 0;
    return float4(cubic.rgb + tent.rgb * ((1 - cubic.w) / tent.w), saturate(tent.w));
}
#endif
