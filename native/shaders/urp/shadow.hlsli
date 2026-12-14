#ifndef LUCIORA_URP_SHADOW
#define LUCIORA_URP_SHADOW
#include "common/per_view.hlsli"
#include "urp/filter_depth.hlsli"

// The camera-relative light basis has a shared 512-block reversed depth interval.
// Each quadrant is independently snapped on the CPU using double precision.
float3 urpShadowPosition(float3 p, uint cascade) {
    float2 xy = float2(dot(p, ShadowRight.xyz), dot(p, ShadowUp.xyz));
    float4 offsets = ShadowOffset[cascade >> 1];
    return float3((xy + ((cascade & 1) ? offsets.zw : offsets.xy)) / ShadowRadii[cascade],
                  .5 + dot(p, KeyDirectionStars.xyz) / 512);
}

#ifndef URP_CASTER
VK_BINDING(4, 0) Texture2D<float> UrpShadowMap : register(t4, space0);
VK_BINDING(7, 0) Texture2D<float4> UrpTransmission : register(t7, space0);
VK_BINDING(19, 0) Texture2D<float4> UrpTransmissionMoment : register(t19, space0);

uint urpCascade(float distance) {
    return (uint)(distance > ShadowRadii.x * .96) + (uint)(distance > ShadowRadii.y * .96) + (uint)(distance > ShadowRadii.z * .96);
}

int2 urpQuadrant(uint cascade) {
    return int2(cascade & 1, cascade >> 1);
}

float3 urpTransmitted(float3 clip, uint cascade) {
    if (!(ViewEffects & LC_COLORED_SHADOWS)) return 1;
    uint w, h;
    UrpTransmission.GetDimensions(w, h);
    int resolution = int(w >> 1);
    float2 xy = (.5 + .5 * clip.xy) * resolution - .5;
    int2 base = int2(floor(xy));
    float2 f = frac(xy);
    float3 transmission = 0;
    float receiver = (clip.z - .5) * 512;
    // Allow for rounding a camera-relative distance to binary16.
    receiver += .02 + abs(receiver) / 2048;
    [unroll]
    for (int j = 0; j < 4; j++) {
        int2 delta = int2(j & 1, j >> 1);
        int2 q = urpQuadrant(cascade) * resolution + clamp(base + delta, 0, resolution - 1);
        float4 sampleValue = UrpTransmission.Load(int3(q, 0));
        float2 weight = lerp(1 - f, f, delta);
        float3 trans = 1;
        [branch]
        if (receiver < sampleValue.w) {
            float4 moment = UrpTransmissionMoment.Load(int3(q, 0));
            trans = exp2(-urpOpticalDepth(sampleValue, moment, receiver));
        }
        transmission += weight.x * weight.y * trans;
    }
    return transmission;
}

float urpBlocker(float2 samplePosition, float3 clip, float2 center, float2 slope, float texel, int2 origin, int size) {
    int2 q = clamp(int2(floor(samplePosition)), 0, size - 1);
    float z = UrpShadowMap.Load(int3(q + origin, 0));
    return (z - clip.z) * 512 + (dot(slope, (q + .5) - center) - .38) * texel;
}

float3 urpShadowFilter(float3 p, float3 normal, uint cascade, int size) {
    if (!(ViewEffects & LC_DIRECTIONAL_SHADOWS)) return urpTransmitted(urpShadowPosition(p, cascade), cascade);
    float texel = 2 * ShadowRadii[cascade] / size;
    float nl = dot(KeyDirectionStars.xyz, normal);
    float3 biased = p + normal * (nl < 0 ? -1 : 1) * (.42 + .88 * sqrt(saturate(1 - nl * nl))) * texel;
    float3 clip = urpShadowPosition(biased, cascade);
    float2 center = (.5 + .5 * clip.xy) * size;
    int2 origin = urpQuadrant(cascade) * size;
    float2 slope = float2(dot(normal, ShadowRight.xyz), dot(normal, ShadowUp.xyz));
    slope *= (nl < 0 ? -1 : 1) / max(.28, abs(nl));
    // Vogel disk in light texels. The blocker search is independent of the reconstruction radius.
    static const float2 disk[16] = {
        float2(.177, 0), float2(-.226, .207), float2(.035, -.394), float2(.285, .371),
        float2(-.522, -.092), float2(.495, -.315), float2(-.165, .615), float2(-.315, -.608),
        float2(.684, .250), float2(-.712, .294), float2(.343, -.734), float2(.254, .809),
        float2(-.765, -.443), float2(.897, -.197), float2(-.548, .779), float2(-.126, -.976)
    };
    float separation = 0;
    float blockers = 0;
    float search = clamp(.00465 * 40 / texel, 2, 8);
    [unroll]
    for (int i = 0; i < 8; ++i) {
        float gap = urpBlocker(center + disk[i * 2] * search, clip, center, slope, texel, origin, size);
        if (gap > 0) {
            separation += gap;
            blockers++;
        }
    }
    // tan(0.266 degrees) is the angular radius of the solar disc.
    float radius = clamp(.00465 * separation / (max(1, blockers) * texel), 0, 10);
    float light = 0;
    if (radius <= 1) {
        // Tent reconstruction at hard contacts, stable under sub-texel camera motion.
        int2 pixel = int2(floor(center));
        float total = 0;
        [unroll]
        for (int y = -1; y <= 1; ++y) {
            [unroll]
            for (int x = -1; x <= 1; ++x) {
                float2 q = pixel + int2(x, y) + .5;
                float2 tent = max(0, 1.5 - abs(q - center));
                float weight = tent.x * tent.y;
                light += weight * step(urpBlocker(q, clip, center, slope, texel, origin, size), 0);
                total += weight;
            }
        }
        light /= total;
    } else {
        [unroll]
        for (int i = 0; i < 16; ++i) {
            float gap = urpBlocker(center + disk[i] * radius, clip, center, slope, texel, origin, size);
            light += step(gap, 0) / 16;
        }
    }
    return light * urpTransmitted(clip, cascade);
}

float3 urpShadow(float3 p, float3 n) {
    if (!(ViewEffects & (LC_DIRECTIONAL_SHADOWS | LC_COLORED_SHADOWS))) return 1;
    uint width, height;
    UrpShadowMap.GetDimensions(width, height);
    float distance = length(p);
    if (distance >= ShadowRadii.w * .96) return 1;
    uint cascade = urpCascade(distance);
    float weight = smoothstep(.80, .96, distance / ShadowRadii[cascade]);
    float3 light = urpShadowFilter(p, n, cascade, int(width / 2));
    if (weight > 0) {
        float3 next = 1;
        if (cascade < 3) next = urpShadowFilter(p, n, cascade + 1, int(width / 2));
        light = lerp(light, next, weight);
    }
    return light;
}

float3 urpVolumeVisibility(float3 p, int size) {
    float distance = length(p);
    if (!(ViewEffects & (LC_DIRECTIONAL_SHADOWS | LC_COLORED_SHADOWS)) || distance >= ShadowRadii.w * .96) return 1;
    uint cascade = urpCascade(distance);
    float3 clip = urpShadowPosition(p, cascade);
    if (!(ViewEffects & LC_DIRECTIONAL_SHADOWS)) return urpTransmitted(clip, cascade);
    int2 uv = int2((.5 + .5 * clip.xy) * size) + urpQuadrant(cascade) * size;
    return step(UrpShadowMap.Load(int3(uv, 0)), clip.z + .00011) * urpTransmitted(clip, cascade);
}
#endif
#endif
