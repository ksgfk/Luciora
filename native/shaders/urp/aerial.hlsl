#include "urp/sky_integral.hlsli"

// Two 32^3 volumes share a 2D image. Keep extinction spectral so the
// horizon does not turn grey when red light outlives blue.
[shader("compute")]
[numthreads(8, 8, 1)]
void CSMain(uint3 thread : SV_DispatchThreadID) {
    float2 uv = (thread.xy + .5) / 32;
    float4 view = mul(InvViewProj, float4(uv * 2 - 1, .5, 1));
    float3 ray = normalize(view.xyz);
    float3 origin = float3(0, URP_GROUND + urpEyeAltitude(), 0);
    float3 t = 1, sum = 0;
    float previous = 0;
    [loop]
    for (uint i = 0; i < 32; ++i) {
        float d = i / 31.0;
        float next = 32 * d * d;
        float3 p = origin + ray * (.5 * (previous + next));
        // Local terrain can be below sea level. Ground-level air extends into valleys.
        p.y = max(URP_GROUND + .005, p.y);
        float altitude = urpRayHeight(urpEyeAltitude(), ray.y, .5 * (previous + next));
        if (p.y <= URP_GROUND + .005) altitude = max(.005, length(p) - URP_GROUND);
        float3 daylight;
        sum += urpInscatter(p, altitude, ray, next - previous, t, daylight);
        previous = next;
        uint2 pixel = thread.xy + uint2(i & 7, i >> 3) * 32;
        Result[pixel] = float4(sum, 1);
        Result[pixel + uint2(0, 128)] = float4(t, 1);
    }
}
