#include "urp/clouds.hlsli"

VK_BINDING(0, 2) RWTexture2D<float4> Result : register(u0, space2);

// Integrate one full sphere per frame. The sky, diffuse field and glossy
// hemisphere read the same direction-space extinction and emission.
[shader("compute")]
[numthreads(8, 8, 1)]
void CSMain(uint3 thread : SV_DispatchThreadID) {
    float3 ray = urpDecodeNormal((thread.xy + .5) / 256);
    float3 normal = normalize(float3(.56, .64, -.53));
    float3 drift = float3(urpWind() * .5, 0);
    float3 sum = 0;
    float t = 1;
    float forward = saturate(dot(ray, CelestialFlash.xyz));
    float3 flash = CelestialFlash.w * float3(2.3, 1.12, 3.16) * (.5 + 3 * pow(forward, 6));
    const float ds = .27;
    [loop]
    for (uint i = 0; i < 18; ++i) {
        float3 p = ray * (1.35 + ds * (i + .5));
        float gas = cloudNoise(p * 1.7 + drift);
        float sheet = dot(p, normal) + (gas - .5) * 1.35;
        float density = exp2(-3 * sheet * sheet);
        if (density < .001) continue;
        float dust = cloudNoise(p * 4.8 - drift);
        float fine = cloudNoise(p * 11 + gas);
        float rho = density * smoothstep(.28, .85, .54 * gas + .32 * dust + .14 * fine);
        float opacity = 1 - exp(-rho * ds);
        float3 emission = lerp(float3(.054, .018, .34), float3(.36, .072, .44), gas * gas);
        emission += float3(.76, .36, .09) * pow(saturate(dust * fine), 3);
        sum += t * opacity * (emission + flash);
        t *= 1 - opacity;
    }
    float3 background = lerp(SkyHorizon.rgb, SkyZenith.rgb, 1 - exp2(-5.45 * abs(ray.y)));
    Result[thread.xy] = float4(sum + t * (background + flash * .22), t);
}
