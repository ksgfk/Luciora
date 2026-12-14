#include <core/platform.hlsli>
#include "screen.hlsli"

VK_BINDING(0, 2) Texture2D<float4> Radiance : register(t0, space2);
VK_BINDING(1, 2) SamplerState LinearClampSampler : register(s1, space2);

struct FilterSettings {
    float2 inverseOutputSize;
    float intensity;
    uint stage;
};
VK_PUSH_CONSTANT ConstantBuffer<FilterSettings> Filter : register(b0);

[shader("vertex")]
ScreenPixel VSMain(uint vertex : SV_VertexID) {
    return screenVertex(vertex);
}

float3 radiance(float2 uv) {
    return clamp(Radiance.SampleLevel(LinearClampSampler, uv, 0).rgb, 0, 65504);
}

[shader("pixel")]
float4 PSMain(ScreenPixel input) : SV_Target0 {
    float2 uv = input.position.xy * Filter.inverseOutputSize;
    uint w, h;
    Radiance.GetDimensions(w, h);
    float2 texel = 1.0 / float2(w, h);
    float3 filtered = 0;
    if (Filter.stage == 0) {
        // Unit-integral lens scatter. A spatially constant emitter retains its radiance.
        [unroll]
        for (int i = 0; i < 4; ++i) {
            float2 delta = float2(i & 1, i >> 1) - .5;
            filtered += radiance(uv + delta * texel) * .25;
        }
    } else {
        float2 d = texel * (Filter.stage == 1 ? 1.0 : .83);
        float3 diagonal = radiance(uv + d) + radiance(uv - d) + radiance(uv + float2(d.x, -d.y)) + radiance(uv + float2(-d.x, d.y));
        float3 axial = radiance(uv + float2(d.x, 0)) + radiance(uv - float2(d.x, 0)) +
                       radiance(uv + float2(0, d.y)) + radiance(uv - float2(0, d.y));
        filtered = (diagonal + 2 * axial + 4 * radiance(uv)) / 16;
    }
    return float4(filtered, Filter.intensity);
}
