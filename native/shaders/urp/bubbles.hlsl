#include "common/lc_target.hlsli"
#include "urp/particle_output.hlsli"
#include "urp/water_bed.hlsli"

struct Bubble {
    float4 position : SV_Position;
    VK_LOCATION(0) nointerpolation float4 sphere : TEXCOORD0;
    VK_LOCATION(1) nointerpolation float weight : TEXCOORD1;
};

// Every cell of a stream uses the same clock. A bubble crossing a voxel
// boundary retains its seed, radius and orbit, also at section boundaries.
[shader("vertex")]
Bubble VSMain(uint vertex : SV_VertexID, uint instance : SV_InstanceID) {
    const float2 corners[] = {float2(-1, -1), float2(1, -1), float2(-1, 1),
                              float2(-1, 1), float2(1, -1), float2(1, 1)};
    uint lanes = (WorldFlags & LC_WORLD_FEWER_MOTES) ? 4 : 12;
    uint end = UrpWorldVolume[URP_RETURN_TABLE + 1];
    if (!end) end = URP_WATER_SECTIONS + 644 * UrpWorldVolume[URP_WATER_SECTIONS - 1] + UrpWorldVolume[URP_RETURN_TABLE - 1];
    uint packed = UrpWorldVolume[end - UrpWorldVolume[URP_RETURN_TABLE + 2] + instance / lanes];
    uint3 cell = (packed.xxx >> uint3(0, 14, 7)) & 127;
    bool drag = (packed & (1u << 21)) != 0;
    int3 block = (CameraBlock & ~15) - 48 + int3(cell);
    int2 lane = block.xz + int(instance % lanes) * int2(31, 97);
    float phase = urpHash(lane);
    // Each clock period traverses an integer number of metres. Retain
    // only the integer part for the periodic hash at long world times.
    float time = WorldSeconds * (5.0 / 1024.0);
    int speed = (drag ? -1 : 1) * ((drag ? 386 : 238) + int(139 * urpHash(lane + 27)));
    float travel = phase + frac(time) * speed;
    float height = frac(travel);
    int id = block.y - int(floor(travel)) - int(floor(time)) * speed;
    int2 seed = lane + id * int2(29, 59);
    float radius = lerp(.013, .037, urpHash(seed + 26));
    float radial = sqrt(urpHash(seed)) * (drag ? .325 : .38);
    float turns = (drag ? 132 : 21) + floor(38 * phase);
    float angle = 6.2831853 * frac(urpHash(seed - 5) + frac(time) * turns);
    float3 p = float3(block - CameraBlock) - CameraFraction + float3(.5, height, .5);
    p.xz += radial * float2(cos(angle), sin(angle)) + .028 * float2(sin(3 * angle), cos(5 * angle));
    float4 clip = mul(ViewProj, float4(p, 1));
    Bubble output = (Bubble)0;
    output.position = float4(2, 2, 0, 1);
    float distance = length(p);
    if (clip.w < .12 || distance >= 18) return output;
    float top = urpLiquidTop(cell, urpWaterSlot(cell));
    float weight = smoothstep(.12, .35, distance) * (1 - smoothstep(14, 18, distance));
    if (top < 1) weight *= smoothstep(radius, 3 * radius, top - height);
    if (weight <= 0) return output;
    // Perspective bounds include the off-axis growth and one filter pixel.
    float2 scale = abs(float2(Proj[0][0], Proj[1][1]));
    clip.xy += corners[vertex] * ((scale * clip.w + abs(clip.xy)) * radius / (clip.w - radius) + 2 * ViewportRect.zw * clip.w);
    output.position = lcTargetClip(clip);
    output.sphere = float4(p, radius);
    output.weight = weight;
    return output;
}

float3 bubbleReflection(float3 p, float3 normal, float3 reflected, float footprint) {
    UrpAirSample air = urpAirAt(p);
    float sky = air.sky;
    float3 ambient = lerp(GroundBounce.rgb, AmbientSky.rgb, .5 + .5 * reflected.y);
    float3 radiance = ambient * (sky + NightVision);
    // The sun and point highlights are filtered over the angular
    // footprint of the pixel on this sphere, including subpixel bubbles.
    float variance = max(.0025, footprint * footprint);
    if (WorldEnvironment == LC_SURFACE && sky > 0) {
        UrpWaterColumn column = urpColumnAt(p);
        float3 light = KeyDirectionStars.xyz;
        float3 entry = p;
        float3 beam = urpWaterBeam(p, column, light, entry);
        float3 visibility = urpShadow(entry, float3(0, 1, 0)) * urpCloudShade(entry);
        float lobe = exp((dot(reflected, light) - 1) / variance) / (6.2831853 * variance);
        radiance += KeyLightRain.rgb * visibility * beam * lobe * smoothstep(0, .3, sky);
    }
    if (LightCount) {
        UrpLightCursor cursor = urpLightsAt(p, false);
        uint i;
        [loop]
        while (urpNextLight(cursor, i)) {
            UrpLight source = UrpLights[i];
            float3 d = urpLightVector(source, p);
            float r2 = dot(d, d);
            if (r2 >= source.radius * source.radius) continue;
            float3 visibility = urpLocalVisibility(i, source, p, d, normal, air.block);
            float width = urpEmitterRoughness(0, r2, source);
            float spread = variance + width * width * width * width;
            float lobe = exp((dot(reflected, urpSafeUnit(d)) - 1) / spread) / (6.2831853 * spread);
            radiance += urpLightRadiance(source, r2) * visibility * lobe;
        }
    }
    return radiance;
}

[shader("pixel")]
UrpParticleOutput PSMain(Bubble input) {
    float3 ray = urpSafeUnit(urpPosition(input.position.xyz));
    float3 center = input.sphere.xyz;
    float radius = input.sphere.w;
    float projected = dot(ray, center);
    float3 miss = (projected * ray - center) / radius;
    float r = length(miss);
    float pixel = max(.001, projected * 2 * ViewportRect.w / (abs(Proj[1][1]) * radius));
    float coverage = saturate((1 - r) / pixel + .5) * min(1, 3.14159265 / (pixel * pixel));
    clip(coverage - .001);
    float cosine = sqrt(saturate(1 - r * r));
    float3 normal = urpSafeUnit(miss - cosine * ray);
    // Two water-air interfaces. The annulus beyond the critical angle
    // reflects all incident light, while the centre transmits the scene.
    float fresnel = urpDielectric(cosine, 1.333);
    float opacity = 2 * fresnel / (1 + fresnel);
    float3 p = ray * (projected - radius * cosine);
    float3 light = bubbleReflection(p, normal, reflect(ray, normal), pixel);
    float alpha = input.weight * coverage * opacity;
    return urpParticle(float4(urpAerial(light, p, 1) * alpha, alpha));
}
