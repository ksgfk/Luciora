#ifndef LUCIORA_URP_WATER_COLUMN
#define LUCIORA_URP_WATER_COLUMN
#include "urp/world_volume.hlsli"
#include "urp/waves.hlsli"
#include "urp/celestial_disc.hlsli"

// Even at a section boundary the complete neighbourhood extends 48 blocks
// along each axis. Fade to the camera medium before the ring can rotate.
float urpColumnWeight(float3 p) {
    if (!(ViewEffects & LC_WORLD_VOLUME)) return 0;
    float3 extent = abs(p);
    return 1 - smoothstep(40, 48, max(extent.x, max(extent.y, extent.z)));
}

UrpWaterColumn urpReceiverColumn(float3 p) {
    UrpWaterColumn local = urpColumnAt(p);
    float weight = urpColumnWeight(p);
    float farDepth = WorldMedium == 1 ? max(0, SurfaceY - p.y) : 0;
    if (farDepth > 0) {
        float tintWeight = local.depth > 0 ? weight : 0;
        local.tint = lerp(WaterTint, local.tint, tintWeight);
        local.turbidity = lerp(Turbidity, local.turbidity, tintWeight);
    }
    local.depth = lerp(farDepth, local.depth, weight);
    return local;
}

// The air-side CSM and projected cloud column start at the refracted
// interface. The submerged segment sees submerged blockers and integrates
// each crossed biome. Away from the voxel ring use the camera medium.
float3 urpWaterBeam(float3 p, UrpWaterColumn column, inout float3 l, inout float3 entry) {
    if (l.y <= 0 || column.depth <= 0) return 1;
    UrpWaterMedium medium = urpWaterMedium(column.tint, column.turbidity);
    const float eta = 1.0 / 1.333;
    // The flat solution predicts the interface. A low-frequency pass
    // advects the sample to the crest before evaluating the short waves.
    float3 flat = -refract(-l, float3(0, 1, 0), eta);
    float3 predicted = p + flat * (column.depth / flat.y);
    float2 slope = urpWaves(predicted, false).gradient;
    float3 first = -refract(-l, normalize(float3(-slope.x, 1, -slope.y)), eta);
    if (first.y > 0) predicted = p + first * (column.depth / first.y);
    UrpWave wave = urpWaves(predicted, true);
    float3 normal = normalize(float3(-wave.gradient.x, 1, -wave.gradient.y));
    float cosine = dot(normal, l);
    float3 incident = -refract(-l, normal, eta);
    if (cosine <= 0 || incident.y <= 0) return 0;
    float distance = column.depth / incident.y;
    float3 opticalDepth = (medium.absorption + medium.scattering) * distance;
    float weight = urpColumnWeight(p);
    float visibility = 1;
    [branch]
    if (weight > 0 && (ViewEffects & LC_WATER_COLUMNS)) {
        UrpSubmergedRay path = urpWaterExit(p, incident, distance);
        opticalDepth = lerp(opticalDepth, path.opticalDepth, weight);
        distance = lerp(distance, path.distance, weight);
        if (path.blocked) visibility = 1 - weight;
    }
    float depth = distance * incident.y;
    float immersion = smoothstep(0, .125, depth);
    float3 port = p + incident * distance;
    float4 jacobian = urpPortJacobian(wave, depth, normal, l, incident);
    // Compare the angular blur with the reciprocal RMS wavenumber of
    // the actual curvature spectrum, in blocks, independent of the eye.
    float radius = dot(l, LunarDusk.xyz) > dot(l, SolarDay.xyz) ? URP_MOON_RADIUS : urpSunRadius();
    float sigma = .5 * distance * radius;
    float3 angular = urpProjectedDisk(normal, l, incident);
    float gain = urpFootprint(jacobian, angular * (sigma * sigma * wave.curvature.y / max(1e-12, wave.curvature.x)));
    float projected = (1 - urpDielectric(cosine, eta)) * cosine / (normal.y * incident.y);
    entry = lerp(entry, port, immersion);
    l = urpSafeUnit(lerp(l, incident, immersion));
    return visibility * lerp(1, exp(-opticalDepth) * (projected * gain), immersion);
}
#endif
