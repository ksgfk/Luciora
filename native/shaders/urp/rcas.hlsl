#include <core/platform.hlsli>
#include "screen.hlsli"

VK_BINDING(0, 2) Texture2D<float4> Reconstructed : register(t0, space2);
struct Sharpness {
    float strength;
    float3 padding;
};
VK_PUSH_CONSTANT ConstantBuffer<Sharpness> Sharpen : register(b0);

[shader("vertex")]
ScreenPixel VSMain(uint vertex : SV_VertexID) {
    return screenVertex(vertex);
}

float3 compress(float3 color) {
    return max(0, color) / (1 + max(0, color));
}

float luma(float3 color) {
    return dot(color, float3(.2126, .7152, .0722));
}

// RCAS in bounded scene-referred space. The cross has a common negative lobe
// limited by the darkest and brightest possible receiver in each colour channel.
[shader("pixel")]
float4 PSMain(ScreenPixel input) : SV_Target0 {
    int2 xy = int2(input.position.xy);
    uint width, height;
    Reconstructed.GetDimensions(width, height);
    int2 last = int2(width, height) - 1;
    float4 source = Reconstructed.Load(int3(xy, 0));
    float3 m = compress(source.rgb);
    float3 a = compress(Reconstructed.Load(int3(max(0, xy - int2(1, 0)), 0)).rgb);
    float3 b = compress(Reconstructed.Load(int3(max(0, xy - int2(0, 1)), 0)).rgb);
    float3 c = compress(Reconstructed.Load(int3(min(last, xy + int2(1, 0)), 0)).rgb);
    float3 d = compress(Reconstructed.Load(int3(min(last, xy + int2(0, 1)), 0)).rgb);
    float3 hi = max(max(a, b), max(c, d));
    float3 lo = min(min(a, b), min(c, d));
    float3 lower = min(lo, m) / max(1e-5, 4 * hi);
    float3 upper = (1 - max(hi, m)) / max(1e-5, 4 * (1 - lo));
    float3 bound = min(lower, upper);
    float3 sum = a + b + c + d;
    float contrast = luma(max(m, hi) - min(m, lo));
    float noise = saturate(abs(luma(sum * .25 - m)) / max(.004, contrast));
    float lobe = min(.1875, min(bound.x, min(bound.y, bound.z))) * Sharpen.strength * (1 - .5 * noise);
    float3 sharpened = saturate((m - lobe * sum) / (1 - 4 * lobe));
    return float4(sharpened / max(1.0 / 65504, 1 - sharpened), source.a);
}
