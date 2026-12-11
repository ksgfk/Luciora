float toAbsorbance(float transmittance) {
    return clamp(-log(max(transmittance, 0.0001)), 0, 4);
}

float oitNormalizeDepth(float4 bounds, float linearDepth) {
    float range = max(bounds.g + bounds.r, 0.0001);
    float depth = clamp(linearDepth + bounds.r, 0, range);
    if (0.75 * range <= 10) return depth / range;
    return depth <= 10 ? depth * 0.075 : 0.75 + (depth - 10) / (range - 10) * 0.25;
}

struct OitBins {
    float4 low : SV_Target0;
    float4 high : SV_Target1;
};

OitBins oitBins(float normalizedDepth, float transmittance) {
    float position = normalizedDepth * 7;
    float absorbance = toAbsorbance(transmittance);
    float values[8];
    [unroll] for (int i = 0; i < 8; ++i)
        values[i] = absorbance * saturate(i + 1 - position);
    OitBins output;
    output.low = float4(values[0], values[1], values[2], values[3]);
    output.high = float4(values[4], values[5], values[6], values[7]);
    return output;
}

float oitSampleTransmittance(float4 low, float4 high, float normalizedDepth, float transmittance) {
    if (high.w == 0) return 1;
    float bins[8] = {low.x, low.y, low.z, low.w, high.x, high.y, high.z, high.w};
    float position = normalizedDepth * 7;
    int bin = clamp(int(floor(position)), 0, 7);
    float fraction = frac(position);
    float previous = bin == 0 ? 0 : bins[max(0, bin - 1)];
    float current = bins[bin] - toAbsorbance(transmittance) * (1 - fraction);
    float absorbance = lerp(previous, current, position >= 8 ? 1 : fraction);
    return clamp(exp(-absorbance), 0.0001, 1);
}
