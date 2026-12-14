#include "urp/sky_integral.hlsli"
#include "urp/sky_chart.hlsli"

[shader("compute")]
[numthreads(8, 8, 1)]
void CSMain(uint3 thread : SV_DispatchThreadID) {
    uint2 size;
    Result.GetDimensions(size.x, size.y);
    if (any(thread.xy >= size)) return;
    float2 uv = float2(thread.xy) / (size - uint2(2, 1));
    float y = uv.y * 2 - 1;
    float elevation = y * abs(y);
    float height = urpEyeAltitude();
    float tangent = -sqrt(urpTangent2(height)) / (URP_GROUND + height);
    float3 ray = urpMeridian(max(tangent, elevation));
    if (thread.x + 1 == size.x) {
        float2 lookup = urpBeamUv(height, ray.y);
        float3 column = TransmittanceLUT.SampleLevel(LinearClampSampler, lookup, 0).rgb;
        float3 depth = urpAirCoefficients(column, urpTurbidity()).extinction;
        Result[thread.xy] = float4(exp(-depth), tangent);
        return;
    }
    ray.xz = urpSkyAzimuth(uv.x, normalize(SolarDay.xz)) * ray.x;
    float3 origin = float3(0, URP_GROUND + urpEyeAltitude(), 0);
    // The clamped tangent samples the open side of the horizon. A
    // rounded discriminant at exactly zero must not flip to ground.
    float distance = urpTopPath(height, ray.y);
    float3 t = 1;
    float3 sum = 0, solar = 0;
    float previous = 0;
    [loop]
    for (int i = 1; i <= 32; ++i) {
        float f = i / 32.0;
        float next = distance * f * f;
        float3 p = origin + ray * (.5 * (previous + next));
        float altitude = urpRayHeight(height, ray.y, .5 * (previous + next));
        float3 daylight;
        sum += urpInscatter(p, altitude, ray, next - previous, t, daylight);
        solar += daylight;
        previous = next;
    }
    // A thin airglow shell at 90 km. The secant through the shell
    // increases toward the horizon, while the lower air extinguishes it.
    float radius = min(1, (URP_GROUND + height) / (URP_GROUND + 90));
    float slant = rsqrt(max(.0001, 1 - radius * radius * (1 - ray.y * ray.y)));
    float3 glow = t * slant * float3(.0035, .007, .025) * (1 - SolarDay.w);
    sum += glow;
    // Stellar contrast follows the moving shadow of the planet. Use
    // airglow as the reference black level for the unresolved stars.
    const float3 luma = float3(.2126, .7152, .0722);
    float contrast = dot(glow, luma) / max(1e-7, dot(solar + glow, luma));
    // Below the geometric horizon the unresolved terrain is seen through the same
    // horizontal air column. Its footprint grows smoothly towards the nadir.
    float below = smoothstep(0, .45, -elevation);
    sum = lerp(sum, GroundBounce.rgb + HazeDensity.rgb * .35, below);
    Result[thread.xy] = float4(sum, contrast);
}
