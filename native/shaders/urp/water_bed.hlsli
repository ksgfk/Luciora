#ifndef LUCIORA_URP_WATER_BED
#define LUCIORA_URP_WATER_BED
#include "urp/atmosphere.hlsli"
#include "urp/water_column.hlsli"
#include "urp/shadow.hlsli"
#include "urp/local.hlsli"

float urpWaterRoughness(float turbulence, float exposed) {
    return .082 + .08 * turbulence + .027 * Rainfall * exposed;
}

// Off-screen light is diffuse. Use the adjacent water sample for the
// propagated-light gate, and the same incident rays as the visible terrain.
float3 urpBedRadiance(Texture2D<float4> atlas, float3 p, float3 ray, float roughness, float3 deep) {
    UrpBedHit hit;
    if (!urpFindBed(p, ray, hit)) return deep;
    float sky = hit.light.y;
    float3 irradiance = lerp(GroundBounce.rgb, AmbientSky.rgb, .5 + .5 * hit.normal.y) * sky;
    const float invPi = 1.0 / 3.14159265;
    if (WorldEnvironment == LC_SURFACE && sky > 0) {
        float3 receiver = hit.p + .005 * hit.normal;
        UrpWaterColumn column = urpColumnAt(receiver);
        float3 l = KeyDirectionStars.xyz;
        float3 entry = receiver;
        float3 beam = urpWaterBeam(receiver, column, l, entry);
        float elevation = saturate(dot(l, hit.normal));
        float entrance = saturate(sky + column.depth / 15);
        float visibility = smoothstep(.43, 1, entrance) * smoothstep(0, .2, sky);
        float3 shadow = urpShadow(entry, float3(0, 1, 0)) * urpCloudShade(entry);
        irradiance += invPi * KeyLightRain.rgb * beam * shadow * elevation * visibility;
    }
    // The last grid cell is the whole near sphere, independent of the
    // projection. Looking upward must not drop the lights below the eye.
    if (LightCount) {
        UrpLightCursor cursor = urpLightsAt(hit.p, true);
        uint i;
        [loop]
        while (urpNextLight(cursor, i)) {
            UrpLight source = UrpLights[i];
            float3 d = urpLightVector(source, hit.p);
            float r2 = dot(d, d);
            if (r2 >= source.radius * source.radius || dot(d, hit.normal) <= 0) continue;
            float3 visibility = urpLocalVisibility(i, source, hit.p, d, hit.normal, hit.light.x);
            float cosine = saturate(dot(urpSafeUnit(d), hit.normal));
            irradiance += invPi * urpLightRadiance(source, r2) * visibility * cosine;
        }
    }
    // The reflected cone starts with the angular width of one output
    // pixel. A GGX slope of alpha deflects the secondary ray by 2 alpha.
    float travel = length(p - hit.p);
    float pixel = 2 * (length(p) + travel) / max(1, OutputRect.y * abs(Proj[1][1]));
    float footprint = (pixel + 2 * roughness * roughness * travel) / max(.05, abs(dot(ray, hit.normal)));
    float3 albedo = urpBedAlbedo(atlas, hit, footprint);
    float3 bed = albedo * (irradiance + hit.emission * hit.emission * 5);
    float range = 1 - smoothstep(12, 16, length(hit.p));
    return lerp(deep, bed, hit.transmission * range);
}
#endif
