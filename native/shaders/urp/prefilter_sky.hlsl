#include "urp/probe_coordinates.hlsli"
VK_BINDING(0, 2) Texture2D<float4> SkyDisk : register(t0, space2);
VK_BINDING(1, 2) VK_IMAGE_FORMAT("rgba16f") RWTexture2D<float4> FilteredDisk : register(u1, space2);

struct Kernel {
    uint level;
    uint pairs;
    float2 inverseSize;
};
VK_PUSH_CONSTANT ConstantBuffer<Kernel> Filter : register(b1);

float3 incident(float3 ray) {
    if (ray.y <= 0) return urpLowerRadiance(ray.y);
    return SkyDisk.SampleLevel(LinearClampSampler, urpProbeUv(ray), 0).rgb;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    float2 uv = (id.xy + .5) * Filter.inverseSize;
    if (any(uv >= 1)) return;
    float3 n = urpProbeRay(uv);
    // Continuous tangent basis around the zenith, including the pole.
    float2 q = n.xz / (1 + n.y);
    float3 tangent = float3(1 - n.x * q.x, -n.x, -n.z * q.x);
    float3 bitangent = float3(-n.x * q.y, -n.z, 1 - n.z * q.y);

    // Split-sum specular IBL, N = V = reflection direction. Sample
    // tan^2(theta_h) = alpha^2 u/(1-u), conditioned on N.L > 0.
    float alpha2 = exp2(3 * (float(Filter.level) - 5));
    float sum = 0;
    float3 flux = 0;
    [loop]
    for (uint i = 0; i < Filter.pairs; ++i) {
        float u = (i + .5) / (Filter.pairs * (1 + alpha2));
        float slope2 = alpha2 * u / (1 - u);
        float nl = (1 - slope2) / (1 + slope2);
        float s, c;
        sincos(i * 1.94161104, s, c); // pi times the golden ratio conjugate
        float3 offset = (tangent * c + bitangent * s) * sqrt(saturate(1 - nl * nl));
        float3 axis = n * nl;
        flux += (incident(axis + offset) + incident(axis - offset)) * nl;
        sum += 2 * nl;
    }
    FilteredDisk[id.xy] = float4(flux / sum, 1);
}
