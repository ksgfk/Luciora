#pragma radray_keyword_group RETURN_PATH "BACKGROUND" "SUBMERGED"
#define BACKGROUND 0
#define SUBMERGED 1
#include "urp/waves.hlsli"
#if RETURN_PATH == SUBMERGED
#include "urp/water_bed.hlsli"
VK_BINDING(3, 2) Texture2D<float4> BedAtlas : register(t3, space2);
#endif
#include "urp/sky_radiance.hlsli"
#include "screen.hlsli"

VK_BINDING(0, 2) Texture2D<float4> CloudRadiance : register(t0, space2);

VK_BINDING(1, 2) Texture2D<float> SceneDepth : register(t1, space2);

VK_BINDING(2, 2) Texture2D<float2> CloudSupport : register(t2, space2);

// The half-resolution samples carry the length actually integrated and
// the optical centroid of that segment. Shorten an overlong tap using
// Beer transmittance before compositing it against the nearer geometry.
float4 compositeClouds(float2 pixel, float2 segment, out float meanDistance) {
    float2 uv = pixel * .5 - .5;
    int2 center = int2(pixel) / 2;
    float extent = min(URP_CLOUD_MARCH, segment.y - segment.x);
    float4 column = 0;
    float weight = 0;
    float distance = 0;
    [unroll]
    for (int y = -1; y <= 1; ++y) {
        [unroll]
        for (int x = -1; x <= 1; ++x) {
            int2 q = center + int2(x, y);
            int3 texel = int3(clamp(q, 0, (int2(ViewportRect.xy) - 1) / 2), 0);
            float4 tap = CloudRadiance.Load(texel);
            float2 support = CloudSupport.Load(texel);
            float2 delta = q - uv;
            float dz = (support.x - extent) / max(1, extent / 8);
            float w = tap.a < 0 ? 0 : exp2(-1.52 * dot(delta, delta)) / (1 + dz * dz);
            if (support.x > extent && tap.a > .0001) {
                float coverage = 1 - pow(max(.00001, 1 - tap.a), extent / support.x);
                tap *= coverage / tap.a;
            }
            column += w * tap;
            distance += w * tap.a * support.y;
            weight += w;
        }
    }
    meanDistance = clamp(distance / max(.000001, column.a), segment.x, segment.y);
    return column / max(.000001, weight);
}

[shader("vertex")]
ScreenPixel VSMain(uint vertex : SV_VertexID) {
    return screenVertex(vertex);
}

[shader("pixel")]
float4 PSMain(ScreenPixel input) : SV_Target0 {
    float depth = SceneDepth.Load(int3(input.position.xy, 0));
    float3 p = urpPosition(float3(input.position.xy, depth > 0 ? depth : .5));
    float fade = depth == 0 ? 1 : urpSkyCoverage(p);
    bool clouds = WorldEnvironment == LC_SURFACE && WorldMedium == 0 && (WorldFlags & LC_WORLD_CLOUDS);
    if (fade <= 0 && !clouds) return 0;
    float3 ray = urpSafeUnit(p);
    if (WorldMedium == 2) return float4(urpParticipatingMedia(WorldFogColor.rgb, input.position.xy * ViewportRect.zw, 256), 1);
    bool submerged = WorldMedium == 1;
    float exitLevel = SurfaceY;
    [branch]
    if (urpAtInterface()) {
        UrpPort dome = urpPort(ray);
        submerged = dome.coverage > .5;
        exitLevel = URP_PORT_RADIUS * ray.y - dome.elevation / dome.normal.y;
    }
    if (submerged) {
        float3 water = urpWaterFog(ray);
        if (ray.y <= 0 || exitLevel < 0) return float4(water, 1);
        float distance = exitLevel / ray.y;
        UrpWave wave = urpWaves(ray * distance, true);
        float3 n = urpSafeUnit(float3(wave.gradient.x, -1, wave.gradient.y));
        float transmission = 1 - urpDielectric(saturate(dot(n, -ray)), 1.333);
        float3 reflected = water;
#if RETURN_PATH == SUBMERGED
        float3 port = ray * distance;
        reflected = urpBedRadiance(BedAtlas, port + .03 * n, reflect(ray, n), urpWaterRoughness(0, wave.rain), water);
#endif
        float3 outside = transmission > 0 ? urpSkyRadiance(refract(ray, n, 1.333)) : water;
        UrpTransport path = urpEyeWater(ray, distance);
        float3 radiance = lerp(reflected, outside, transmission * EyeSky);
        return float4(path.S + path.T * radiance, 1);
    }
    float2 uv = input.position.xy * ViewportRect.zw;
    float4 layer = 0;
    if (clouds) {
        float2 segment = urpCloudSegment(ray, urpCloudLimit(length(p), fade));
        [branch]
        if (segment.y > segment.x) {
            float meanDistance;
            layer = compositeClouds(input.position.xy, segment, meanDistance);
            float z = -mul((float3x3)ViewRotation, ray).z * meanDistance;
            float4 path = urpVolumePath(uv, z);
            layer.rgb = path.rgb * layer.a + path.a * layer.rgb;
        }
    }
    if (fade <= 0) return layer;
    float3 sky = urpParticipatingMedia(urpSkyRadiance(ray), uv, 256);
    return layer + (1 - layer.a) * fade * float4(sky, 1);
}
