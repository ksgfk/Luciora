#ifndef LUCIORA_URP_SKY_INTEGRAL
#define LUCIORA_URP_SKY_INTEGRAL
#include "urp/scattering.hlsli"
VK_BINDING(0, 2) VK_IMAGE_FORMAT("rgba16f") RWTexture2D<float4> Result : register(u0, space2);
VK_BINDING(1, 2) Texture2D<float4> TransmittanceLUT : register(t1, space2);
VK_BINDING(2, 2) Texture2D<float4> MultiScatteringLUT : register(t2, space2);

float3 urpSolarIrradiance() {
    return URP_SOLAR_SPECTRUM * (1 - .69 * Rainfall);
}

float3 urpLightInAir(UrpAir air, float altitude, float3 up, float3 ray, float3 direction, float radius) {
    float mu = dot(ray, direction);
    float elevation = dot(up, direction);
    float2 coord = urpMultiUv(altitude, elevation);
    float3 direct = urpDiskBeam(TransmittanceLUT, altitude, elevation, radius);
    float3 diffuse = MultiScatteringLUT.SampleLevel(LinearClampSampler, coord, 0).rgb;
    float3 single = direct * (air.rayleigh * (.75 * URP_INV_4PI * (1 + mu * mu)) + air.mie * urpHG(mu, .8));
    return single + diffuse * (air.rayleigh + air.mie);
}

float3 urpInscatter(float3 p, float altitude, float3 ray, float ds, inout float3 t, out float3 daylight) {
    UrpAir air = urpAir(altitude);
    float3 up = normalize(p);
    float3 source = urpLightInAir(air, altitude, up, ray, SolarDay.xyz, urpSunRadius()) * urpSolarIrradiance();
    float3 weight = t * urpSourceIntegral(air.extinction, ds);
    daylight = weight * source;
    // Incident lunar irradiance shares the atmosphere, independently
    // from which luminary currently owns the shadow map.
    float3 lunar = float3(AmbientSky.w, GroundBounce.w, SkyZenith.w);
    [branch]
    if (SkyHorizon.w > 0 && LunarDusk.y > -.4)
        source += urpLightInAir(air, altitude, up, ray, LunarDusk.xyz, URP_MOON_RADIUS) * lunar;
    float3 integrated = weight * source;
    t *= exp(-air.extinction * ds);
    return integrated;
}
#endif
