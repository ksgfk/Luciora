#include <core/platform.hlsli>
#pragma radray_keyword_group GEOMETRY "IMMEDIATE" "INSTANCED"
#pragma radray_keyword_group PHASE "FORWARD" "BOUNDS" "TRANSMITTANCE" "ACCUMULATE"
#define IMMEDIATE 0
#define INSTANCED 1
#define FORWARD 0
#define BOUNDS 1
#define TRANSMITTANCE 2
#define ACCUMULATE 3

#if defined(LUCIORA_URP) && !defined(URP_WEATHER)
#define LC_PARTICLE
#endif
#include "common/mc_fog_oit.hlsli"
#ifdef LUCIORA_URP
#include "urp/clusters.hlsli"
#include "urp/point_shadow.hlsli"
#include "urp/shadow.hlsli"
VK_BINDING(14, 0) Texture2D<float> UrpDepthPyramid : register(t14, space0);

#ifdef URP_WEATHER
#include "urp/scattering.hlsli"
// Henyey-Greenstein lobes normalized to unit mean over the sphere.
// The forward lobe of clear droplets is narrower than the one for snow.
float precipitationPhase(float mu, float snow) {
    float forward = urpHG(mu, lerp(.84, .66, snow));
    float backward = urpHG(mu, -.28);
    return 4 * 3.14159265 * lerp(forward, backward, lerp(.12, .29, snow));
}
#endif

float3 particleRadiance(float3 p, float snow = 0) {
    UrpLightCursor cursor = urpLightsAt(p, false);
    float3 sum = 0;
    uint id;
    [loop]
    while (urpNextLight(cursor, id)) {
        UrpLight source = UrpLights[id];
        float3 d = urpLightVector(source, p);
        float r2 = dot(d, d);
        if (r2 >= source.radius * source.radius) continue;
        float3 radiance = urpLightRadiance(source, r2);
#ifdef URP_WEATHER
        float cosine = dot(urpSafeUnit(p), urpSafeUnit(d));
        radiance *= precipitationPhase(cosine, snow);
#endif
        sum += radiance * urpPointVisibility(id, p, d, 0);
    }
    return sum;
}
#endif
VK_BINDING(5, 2) Texture2D<float4> Sampler2 : register(t5, space2);
VK_BINDING(6, 2) SamplerState Sampler2State : register(s6, space2);

struct Vertex {
#if GEOMETRY == INSTANCED
    VK_LOCATION(0) float2 corner : TEXCOORD0;
    VK_LOCATION(1) float2 uvMask : TEXCOORD1;
    VK_LOCATION(2) float4 posScale : TEXCOORD2;
    VK_LOCATION(3) float4 rotation : TEXCOORD3;
    VK_LOCATION(4) float4 uvRect : TEXCOORD4;
    VK_LOCATION(5) float4 color : TEXCOORD5;
#if PHASE == FORWARD || PHASE == ACCUMULATE || defined(URP_WEATHER)
    VK_LOCATION(6) int2 light : TEXCOORD6;
#endif
#else
    VK_LOCATION(0) float3 position : TEXCOORD0;
    VK_LOCATION(1) float2 uv : TEXCOORD1;
    VK_LOCATION(2) float4 color : TEXCOORD2;
#if PHASE == FORWARD || PHASE == ACCUMULATE || defined(URP_WEATHER)
    VK_LOCATION(3) int2 light : TEXCOORD3;
#endif
#endif
};

float3 rotateCorner(float2 corner, float4 q) {
    float4 square = q * q;
    float3 axisX = float3(square.x - square.y - square.z + square.w,
                          2 * (q.x * q.y + q.z * q.w), 2 * (q.x * q.z - q.y * q.w));
    float3 axisY = float3(2 * (q.x * q.y - q.z * q.w),
                          square.y - square.x - square.z + square.w, 2 * (q.y * q.z + q.x * q.w));
    return (axisX * corner.x + axisY * corner.y) / dot(q, q);
}

[shader("vertex")]
Pixel VSMain(Vertex input) {
    Pixel pixel;
#if GEOMETRY == INSTANCED
    float3 position = rotateCorner(input.corner, input.rotation) * input.posScale.w + input.posScale.xyz;
    pixel.uv = float2(input.uvMask.x > 0.5 ? input.uvRect.y : input.uvRect.x, input.uvMask.y > 0.5 ? input.uvRect.w : input.uvRect.z);
    float4 color = mcWorldColor(input.color.bgra);
#else
    float3 position = input.position;
    pixel.uv = input.uv;
    float4 color = mcWorldColor(input.color);
#endif
    pixel.position = mcClipPosition(position);
    pixel.color = color;
#ifdef URP_WEATHER
    // WeatherEffectRenderer labels snow in the unused light bits. Keep
    // the same coverage in all three OIT subpasses and in sorted rendering.
    int2 light = input.light;
    bool snow = (light.x & 0xff00) == 0x5a00 && (light.y & 0xff00) == 0;
    if (snow) light.x &= 255;
    pixel.weather = float2(snow, saturate(light.y / 240.0));
#endif
#ifdef LC_PARTICLE
    pixel.particle = float3(0, 0, .24);
#if GEOMETRY == INSTANCED
    pixel.particle.z = clamp(abs(input.posScale.w) * .9, .025, .48);
#endif
#endif
#if PHASE == FORWARD || PHASE == ACCUMULATE
#ifdef LC_PARTICLE
    int2 light = input.light;
    if ((light.x & 0xf000) == 0x5000 && (light.y & 0xff00) == 0) {
        pixel.particle.x = (light.x >> 8) & 15;
        light.x &= 255;
    }
    pixel.particle.y = saturate(light.y / 240.0);
    float4 lighting = Sampler2.SampleLevel(Sampler2State, mcLightmapUV(light), 0);
    if (pixel.particle.x == 0) pixel.color *= lighting;
    if (pixel.particle.x > 6) pixel.color.rgb *= .23 + .77 * lighting.rgb;
#elif defined(URP_WEATHER)
    pixel.color *= Sampler2.SampleLevel(Sampler2State, mcLightmapUV(light), 0);
#else
    pixel.color *= Sampler2.SampleLevel(Sampler2State, mcLightmapUV(input.light), 0);
#endif
    pixel.fogDistance = float2(length(position), max(length(position.xz), abs(position.y)));
#endif
    return pixel;
}

[shader("pixel")]
MC_PHASE_TARGET PSMain(Pixel input) MC_PHASE_SEMANTIC {
    float4 color = Sampler0.Sample(Sampler0State, input.uv) * input.color * ColorModulator;
    if (color.a < 0.1) discard;
#ifdef LUCIORA_URP
    float3 p = urpPosition(input.position.xyz);
    uint w, h;
    UrpDepthPyramid.GetDimensions(w, h);
    if ((ViewEffects & LC_SOFT_PARTICLES) && w == uint(ViewportRect.x) && h == uint(ViewportRect.y)) {
        float z = UrpDepthPyramid.Load(int3(input.position.xy, 0));
        float scene = length(urpPosition(float3(input.position.xy, z)));
        float separation = scene - length(p);
#ifdef LC_PARTICLE
        color.a *= smoothstep(0, input.particle.z, separation);
#else
        color.a *= smoothstep(0, .24, separation);
#endif
        if (color.a < .001) discard;
    }
#if PHASE == FORWARD || PHASE == ACCUMULATE
#ifdef LC_PARTICLE
    uint kind = uint(input.particle.x);
    if (kind > 0 && kind <= 6) {
        // Keep the sprite's spectral ratios in scene-linear space. Emission
        // bypasses the vanilla light map but still traverses fog and exposure.
        float intensity = kind == 1 ? 6 : kind == 2 ? 5 : kind == 3 ? 8 : kind == 4 ? 12 : kind == 5 ? 3 : 2;
        color.rgb *= intensity;
    } else {
        float3 local = particleRadiance(p);
        if (kind == 0) {
            color.rgb *= 1 + .25 * local;
        } else {
            float3 l = KeyDirectionStars.xyz;
            float cosine = dot(urpSafeUnit(p), l);
            float g = kind == 7 ? .32 : kind == 8 ? .08 : .68;
            float d = 1 + g * g - 2 * g * cosine;
            float phase = (1 - g * g) * rsqrt(d) / d;
            float sky = WorldEnvironment == LC_SURFACE ? input.particle.y : 1;
            float3 direct = urpShadow(p, l) * urpCloudShade(p) * KeyLightRain.rgb;
            color.rgb *= .17 + sky * (AmbientSky.rgb + .25 * direct * phase) + .25 * local;
        }
    }
#elif defined(URP_WEATHER)
    float snow = input.weather.x;
    float3 l = KeyDirectionStars.xyz;
    float phase = precipitationPhase(dot(urpSafeUnit(p), l), snow);
    float3 sun = urpShadow(p, l) * urpCloudShade(p) * KeyLightRain.rgb;
    float3 direct = phase * sun * input.weather.y + particleRadiance(p, snow);
    float3 diffuse = AmbientSky.rgb * input.weather.y + .25 * direct;
    // Retain the original pigment and lightmap under indirect light.
    color.rgb = lerp(color.rgb, diffuse, lerp(.84, .91, snow));
#endif
#endif
#endif
#ifdef URP_WEATHER
    color.a *= lerp(.35, .80, input.weather.x);
#endif
    return mcFoggedFragment(input, color);
}
