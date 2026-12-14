#ifndef LUCIORA_URP_CLOUDS
#define LUCIORA_URP_CLOUDS
#include "urp/atmosphere.hlsli"
#include "urp/noise.hlsli"
#include "urp/scattering.hlsli"

float cloudNoise(float3 p) {
    float k = floor(p.z);
    float t = frac(p.z);
    const float2 stride = float2(37, 113);
    float2 q = p.xy + k * stride;
    return lerp(urpNoise(q), urpNoise(q + stride), t * t * (3 - 2 * t));
}

// A shared weather field fixes cloud shadows to the same drifting, vertically sculpted volume.
float cloudDensity(float3 p, bool detail) {
    float h = p.z;
    if (h < 0 || h > 1) return 0;
    float rain = KeyLightRain.w;
    float field = urpCloudMass(p.xy) - .493 - .085 * Climate.y + .25 * rain - .068 * KeyDirectionStars.w;
    field -= .31 * h * h + .16 * (1 - smoothstep(0, .19, h));
    if (field < -.16) return 0;
    field += .24 * (cloudNoise(p * float3(3, 3, 2.3)) - .5);
    if (detail) {
        field += .092 * (cloudNoise(p * float3(8, 8, 5.6) + 7.31) - .5);
        field += .034 * (cloudNoise(p * float3(21, 21, 15.1)) - .5);
    }
    return smoothstep(-.014, .089, field) * smoothstep(0, .09, h) * (1 - smoothstep(.82, 1, h));
}

float cloudExtinction() {
    return .068 + .032 * KeyLightRain.w;
}

float4 cloudLayer(float3 ray, float2 pixel, uint frame, float2 segment, out float cloudDepth) {
    cloudDepth = 0;
    const float thickness = URP_CLOUD_THICKNESS;
    float eye = float(CameraBlock.y) + CameraFraction.y;
    float base = urpCloudBase();
    float entry = segment.x;
    float exit = segment.y;
    if (exit <= entry) return 0;
    float2 wind = urpWind();
    float3 origin = float3(urpWorldXZ(0) / 128 + wind, (eye - base) / thickness);
    const float3 scale = float3(1.0 / 128, 1.0 / 128, 1.0 / thickness);
    float3 velocity = ray.xzy * scale;
    float3 dir = KeyDirectionStars.xyz;
    float3 sunward = dir.xzy * scale;
    float rain = KeyLightRain.w;
    float mu = dot(dir, ray);
    float phase = .82 * urpHG(mu, .68) + .18 * urpHG(mu, -.29);
    float distanceFade = 1 - smoothstep(950, URP_CLOUD_RANGE, entry);
    // The cirrus sheet is at the top of the volume. It moves to the
    // foreground above the slab and must not shine through clipped terrain.
    float sheet = ray.y > 0 ? exit : entry;
    float3 farPoint = origin + velocity * sheet;
    float veil = urpNoise(farPoint.xy * float2(1, 5) + 7.24) * .36 + urpCloudMass(farPoint.xy + 31) * .64;
    float3 high = AmbientSky.rgb * .6 + KeyLightRain.rgb * .83;
    float veilAlpha = smoothstep(.52, .78, veil) * .18 * distanceFade * (1 - rain) * smoothstep(.97, 1, farPoint.z);
    float3 fill = (.76 * AmbientSky.rgb + .19 * SkyHorizon.rgb) * (1 - .63 * rain);
    float3 mist = lerp(SkyHorizon.rgb, urpBaseSky(ray), .68);
    float3 radiance = 0;
    float transmission = 1;
    const int steps = 28;
    float ds = min(URP_CLOUD_MARCH, exit - entry) / steps;
    float jitter = urpBlueNoise(uint2(pixel), frame);
    [loop]
    for (int i = 0; i < steps; ++i) {
        float3 p = origin + velocity * (entry + ds * (i + jitter));
        float rho = cloudDensity(p, true);
        if (rho < .001) continue;
        float extinction = cloudExtinction();
        float tau = 0;
        [unroll]
        for (uint j = 0; j < 4; ++j) {
            float stepLength = float(6u << j);
            tau += cloudDensity(p + (1.5 * stepLength - 6) * sunward, false) * stepLength;
        }
        tau *= extinction;
        float direct = exp(-tau);
        float powder = 1 - exp(-2 * rho * extinction * 12);
        float phaseLight = phase * 3.14159265 * direct * lerp(1 + powder, 1, saturate(mu));
        float multiple = .46 * exp(-.41 * tau) + .19 * exp(-.13 * tau);
        float3 scatter = fill * (.45 + .75 * p.z) + KeyLightRain.rgb * (phaseLight + multiple);
        if (CelestialFlash.w > 0) {
            float alignment = saturate(dot(ray, CelestialFlash.xyz));
            float channel = exp2(-22 * (1 - alignment)) * exp(-abs(p.z - .34) * 3);
            scatter += CelestialFlash.w * float3(7.1, 8.4, 12) * channel * (.36 + powder);
        }
        float opacity = 1 - exp(-rho * ds * extinction);
        cloudDepth += transmission * opacity * (entry + ds * (i + jitter));
        radiance += transmission * opacity * scatter;
        transmission *= 1 - opacity;
        if (transmission < .012) break;
    }
    cloudDepth = transmission < .999 ? cloudDepth / (1 - transmission) : exit;
    float aerial = smoothstep(220, 1800, entry) * .80;
    float3 column = lerp(radiance, mist * (1 - transmission), aerial);
    float coverage = (1 - transmission) * distanceFade;
    float4 lowLayer = float4(column * distanceFade, coverage);
    float4 highLayer = float4(high * veilAlpha, veilAlpha);
    return ray.y < 0 ? highLayer + (1 - veilAlpha) * lowLayer : lowLayer + (1 - coverage) * highLayer;
}
#endif
