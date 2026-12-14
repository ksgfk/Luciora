#include "urp/trace.hlsli"
#include "urp/reflection_footprint.hlsli"
VK_BINDING(0, 2) Texture2D<float> Pyramid : register(t0, space2);
VK_BINDING(1, 2) RWTexture2D<float4> Errors : register(u1, space2);

[shader("compute")]
[numthreads(64, 1, 1)]
void CSMain(uint3 thread : SV_DispatchThreadID) {
    if (thread.y >= 5) {
        float x = (thread.x + .5) / 256 - 1;
        float3 q = float3(12 * x, 3, -15);
        float3 d = q - float3(1, -2, -3);
        float3 n = normalize(float3(.12 * x, 1, -.05 - .25 * abs(x)));
        float3 plane = thread.y == 5 ? float3(0, 0, 1) :
                       thread.y == 6 ? float3(.82, -.5, 1) : float3(0, 1, .41);
        float3 crossing = float3(.5 + .5 * q.xy / 15, 1.0 / 15);
        float2 gradient = 2 * plane.xy / (dot(q, plane) * ViewportRect.xy);
        float roughness = .17 + .09 * x;
        Errors[thread.xy] = urpReflectionAxes(crossing, gradient, q, length(d), normalize(d), n, roughness * roughness, 12);
        return;
    }
    float x = thread.y == 0 ? -.21 : thread.y == 1 ? .21 : thread.y == 2 ? -.75 : .75;
    float depth = 13 + 28 * (thread.x + .5) / 512;
    float3 origin = float3(4 * x, 2 + .5 * max(0, x), -4);
    float3 target = float3(x * depth, -2 + .125 * max(0, x) * depth, -depth);
    if (thread.y == 4) {
        // The projected crossing would be in the first empty pixel.
        // A silhouette cannot be extended behind a ray by a plane fit.
        float gap = .16 + .30 * (thread.x + .5) / 512;
        origin = urpPosition(float3(54, 86 + gap, .13));
        target = urpPosition(float3(54, 77 + gap, .04));
    }
    float2 hit, slope;
    float3 crossing;
    bool found = urpTraceRay(Pyramid, origin, normalize(target - origin) * 72, .14, 64, true, hit, crossing, slope);
    float3 expected = float3(.5 + .5 * target.xy / depth, 1 / depth);
    Errors[thread.xy] = float4(found, abs(crossing.xy - expected.xy) * ViewportRect.xy, abs(crossing.z * depth - 1));
}
