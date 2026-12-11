float4 lcComposite(float4 accumulated, float opticalDepth) {
    float transmittance = clamp(exp(-opticalDepth), 0.0001, 1);
    float coverage = 1 - (transmittance < 0.02 ? 0 : transmittance);
    if (coverage < 0.00001 && dot(accumulated.rgb, float3(1, 1, 1)) < 0.00001) discard;
    float normalization = accumulated.a > 0.00001 ? coverage / accumulated.a : 1;
    return float4(accumulated.rgb * normalization, coverage);
}

float4 lcCullBounds(float4 bounds, column_major float4x4 projection) {
    float opaqueDepth = projection[2][3] / (bounds.a + projection[2][2]);
    return float4(bounds.r, min(bounds.g, opaqueDepth), bounds.ba);
}
