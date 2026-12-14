#ifndef LUCIORA_URP_WATER
#define LUCIORA_URP_WATER
#include "urp/atmosphere.hlsli"
#include "urp/shadow.hlsli"
#include "urp/local.hlsli"
#include "urp/water_bed.hlsli"
#include "urp/water_transfer.hlsli"

VK_BINDING(5, 0) Texture2D<float4> UrpOpaqueScene : register(t5, space0);
#include "urp/reflection.hlsli"

float2 urpScreen(float3 p) {
    float4 clip = mul(ViewProj, float4(p, 1));
    return clip.xy / max(.0001, clip.w) * .5 + .5;
}

float4 urpOpaque(float2 uv) {
    int2 xy = clamp(int2(uv * ViewportRect.xy), 0, int2(ViewportRect.xy) - 1);
    return UrpOpaqueScene.Load(int3(xy, 0));
}

float2 urpRainRipples(float2 q) {
    float time = frac(WorldSeconds * (5.0 / 1024));
    float2 v = q * 2;
    float2 drops = urpRing(v, urpHash(int2(floor(v))), time);
    v = q * 4 + .31;
    return drops + .6 * urpRing(v, urpHash(int2(floor(v)) + 61), time);
}

// Blend phase-offset traversals. Neither animation's discontinuity contributes at its wrap.
float2 urpFlowNormal(float2 q, float2 flow) {
    float phase = frac(WorldSeconds * (315.0 / 1024));
    float2 a = q - flow * phase, b = q - flow * frac(phase + .5);
    float2 first = float2(urpNoise(a), urpNoise(a + 44.3));
    float2 second = float2(urpNoise(b), urpNoise(b + 44.3));
    return lerp(second, first, 1 - abs(2 * phase - 1)) - .5;
}

float4 urpRefractScene(float3 p, float3 ray, float3 n, out float3 receiver) {
    float2 uv = urpScreen(p);
    float4 base = urpOpaque(uv);
    receiver = urpSafeUnit(p) * max(length(p), base.a);
    float2 hit;
    // Compress the footprint in projected coordinates. Interpolating colors
    // from the straight and bent paths produces two copies of the shoreline.
    float travel = min(56, max(0, dot(n, p - receiver)) / max(.01, -dot(n, ray)));
    float3 endpoint = p + ray * travel;
    float2 desired = urpScreen(endpoint) - uv;
    float2 room = max(0, lerp(uv, 1 - uv, step(0, desired)) - 4 * ViewportRect.zw);
    float2 ratio = room / max(.0001, abs(desired));
    float free = min(ratio.x, ratio.y);
    // Reserve a third of the remaining footprint for depth changes beyond
    // the local plane. A saturated displacement collapses many rows into one.
    float coverage = free * rsqrt(2.25 + free * free);
    float w0 = mul(ViewProj, float4(receiver, 1)).w;
    float w1 = mul(ViewProj, float4(endpoint, 1)).w;
    if (w1 <= 0 || travel <= .01) return base;
    float t = coverage * w0 / max(.001, lerp(w1, w0, coverage));
    ray = urpSafeUnit(lerp(receiver, endpoint, t) - p);
    if (urpTrace(UrpDepthPyramid, p - n * .018, ray * 56, .13, 48, hit)) {
        float2 margin = min(hit, 1 - hit) * ViewportRect.xy;
        float confidence = smoothstep(1, 6, min(margin.x, margin.y));
        hit = lerp(uv, hit, confidence);
        int2 xy = clamp(int2(hit * ViewportRect.xy), 0, int2(ViewportRect.xy) - 1);
        float depth = UrpDepthPyramid.Load(int3(xy, 0));
        if (depth <= 0) return base;
        float3 q = urpPosition(float3(hit * ViewportRect.xy, depth));
        if (dot(n, q - p) < -.01 && dot(q - p, ray) > .015 && length(q) > length(p)) {
            receiver = q;
            return urpOpaque(hit);
        }
    }
    return base;
}

// Incident irradiance feeds the water column. Only light on the eye side
// of the interface contributes a direct specular image of the emitter.
float3 urpWaterSources(float3 p, float3 n, float3 v, float block, float roughness, float eta,
                       UrpWaterMedium water, inout float3 irradiance) {
    UrpLightCursor cursor = urpLightsAt(p, false);
    float nv = max(.01, saturate(dot(n, v)));
    bool below = eta > 1;
    float3 reflection = 0;
    uint id;
    [loop]
    while (urpNextLight(cursor, id)) {
        UrpLight source = UrpLights[id];
        float3 d = urpLightVector(source, p);
        float r2 = dot(d, d);
        if (r2 >= source.radius * source.radius) continue;
        float3 l = d * rsqrt(max(.0001, r2));
        float nl = dot(n, l);
        bool submerged = below == (nl > 0);
        float3 exterior = submerged ? water.absorption + water.scattering : 0;
        float3 visibility = urpLocalVisibility(id, source, p, d, nl < 0 ? -n : n, block, exterior);
        if (!any(visibility > 0)) continue;
        float3 light = urpLightRadiance(source, r2) * visibility;
        float transmission = submerged ? 1 : 1 - urpDielectric(abs(nl), 1.0 / 1.333);
        irradiance += light * (abs(nl) * transmission);
        if (nl <= 0) continue;
        float3 h = urpSafeUnit(v + l);
        float spec = urpGgx(nl, nv, saturate(dot(n, h)), urpEmitterRoughness(roughness, r2, source));
        reflection += light * (nl * spec * urpDielectric(saturate(dot(h, v)), eta));
    }
    return reflection;
}

float3 urpWater(float3 p, float3 n, float2 light, float3 tint, uint material, uint fluid, float opacity, UrpTransport path) {
    float distance = length(p);
    float3 v = urpSafeUnit(-p);
    bool basin = (fluid & URP_BASIN) != 0;
    bool below = WorldMedium == 1 && !basin;
    [branch]
    if (urpAtInterface() && !basin) below = urpPort(-v).coverage > .5;
    float2 q = urpWorldXZ(p);
    float2 flow = urpFlow(fluid);
    float height = ((fluid >> 16) & 255) / 255.0;
    float turbulence = 0;
    float exposed = ((material >> 22) & 3) == 1 ? 1 : 0;
    float2 gradient = 0;
    float2 cascade = 0;
    float foam = 0;
    float fade = 1 - smoothstep(20, 96, distance);
    if (abs(n.y) > .46 && !(fluid & URP_FALL)) {
        UrpWave wave = urpWaves(p, true);
        gradient = wave.gradient;
        float speed = (fluid & URP_STREAM) ? 1.4 + 1.7 * (1 - height) : .14;
        gradient += urpFlowNormal(q * 4, flow * speed) * (.035 + .09 * length(flow));
        if (Rainfall > 0 && exposed > 0) gradient += urpRainRipples(q) * (.13 * Rainfall);
        if (fluid & (URP_LIFT | URP_DRAG | URP_IMPACT)) {
            float2 center = frac(q) - .5;
            float radius = length(center);
            float jet = 1 - smoothstep(.12, .51, radius);
            float2 tangent = float2(-center.y, center.x) / max(.01, radius);
            float signFlow = fluid & URP_DRAG ? -1 : 1;
            float angle = URP_TAU * frac(WorldSeconds * (165.0 / 1024)) - signFlow * radius * 28;
            gradient += jet * (tangent * .18 + center * cos(angle) * .32) * signFlow;
            turbulence += jet * ((fluid & URP_DRAG) ? .52 : 1);
        }
        if (basin || (fluid & URP_CONTAINED)) gradient *= .25;
        foam += smoothstep(.075, .145, length(wave.gradient)) * smoothstep(.015, .055, wave.displacement.y);
        foam += saturate(wave.wake);
    } else {
        float3 tangent = urpSafeUnit(cross(n, float3(0, 1, 0)));
        float y = CameraBlock.y + CameraFraction.y + p.y;
        float across = dot(q, tangent.xz);
        float lateral = dot(flow, tangent.xz);
        float2 eddy;
        if (fluid & URP_FALL) {
            float travel = urpFallTime(max(0, urpCrest(fluid) - y));
            // 6.25 Hz repeats on the 256-cell noise lattice when the
            // simulation clock wraps. Smaller eddies inherit the same phase.
            float2 ribbon = float2((across - lateral * travel) * 8,
                                   travel * 6.25 - frac(WorldSeconds * (25.0 / 1024)) * 256);
            float2 coarse = float2(urpNoise(ribbon), urpNoise(ribbon + 44.3)) - .5;
            float2 fine = ribbon * 2 + coarse;
            cascade = float2(urpNoise(fine + 19), urpNoise(fine + 73)) - .5;
            eddy = lerp(coarse, cascade, .25);
        } else {
            float velocity = sqrt(1 + 2 * 9.81 * (1 - height));
            eddy = urpFlowNormal(float2(across * 8, y * 2), float2(lateral, -velocity * 3));
        }
        n = urpSafeUnit(n + (tangent * eddy.x + float3(0, .48 * eddy.y, 0)) * (.36 * fade));
        turbulence = (fluid & URP_FALL) ? saturate(.28 + eddy.x * .67) : .05;
    }
    float3 normal = urpSafeUnit(n - sign(n.y) * float3(gradient.x, 0, gradient.y) * fade);
    if (dot(normal, v) < 0) normal = n;
    float3 reflected = reflect(-v, normal);
    float nv = saturate(dot(normal, v));
    float eta = below ? 1.333 : 1 / 1.333;
    float fresnel = urpDielectric(nv, eta);
    float3 refracted = refract(-v, normal, eta);
    float open = WorldEnvironment == LC_SURFACE ? smoothstep(.02, .98, light.y) : .35;
    float3 sun = KeyLightRain.rgb * urpCloudShade(p) * urpShadow(p, n) * open;
    float3 irradiance = AmbientSky.rgb * (.06 + .94 * open) + sun * max(0, KeyDirectionStars.y)
                      + float3(1, .53, .30) * light.x * light.x * (LightCount > 0 ? .37 : 1);
    UrpWaterMedium water = urpWaterMedium(sqrt(saturate(tint)), (material >> 24) / 255.0);
    float roughness = urpWaterRoughness(turbulence, exposed);
    float3 lamps = urpWaterSources(p, normal, v, light.x, roughness, eta, water, irradiance);
    float3 deepRadiance = water.response * irradiance;
    irradiance *= path.T;
    float3 body = deepRadiance * path.T;
    float3 reflection = below ? water.response * irradiance : path.T * urpProbe(reflected, roughness, open);
    uint width, heightPixels;
    UrpOpaqueScene.GetDimensions(width, heightPixels);
    bool snapshot = width == uint(ViewportRect.x) && heightPixels == uint(ViewportRect.y);
    bool transmit = snapshot && (ViewEffects & LC_WATER_REFRACTION);
    bool reflectScene = snapshot && (ViewEffects & LC_WATER_REFLECTIONS);
    if (below && fresnel < 1) {
        body = path.T * urpProbe(refracted, roughness, open);
        if (transmit) {
            float2 exitUv;
            if (urpTrace(UrpDepthPyramid, p - n * .024, refracted * 72, .12, 48, exitUv)) {
                float4 hit = urpOpaque(exitUv);
                if (hit.a > distance + .02) body = urpThroughInterface(path, hit.rgb);
            }
        }
    } else if (transmit && !below) {
        float3 receiver;
        float4 floorColor = urpRefractScene(p, refracted, n, receiver);
        floorColor.rgb = urpThroughInterface(path, floorColor.rgb);
        float thickness = min(72, length(receiver - p));
        if (basin) {
            thickness = min(thickness, max(.08, height - .29) / max(.2, nv));
            body = urpWaterPath(water, thickness, floorColor.rgb, irradiance);
        } else {
            body = urpTransmittedWater(p, receiver, water, thickness, floorColor.rgb, irradiance);
        }
        float contact = thickness * max(.15, nv);
        foam += (1 - smoothstep(.015, .26, contact)) * (.72 + .18 * turbulence);
    }
    if (reflectScene && distance < 72) {
        // Resolve the residual cone only after testing screen visibility.
        float4 traced = urpInterfaceReflection(UrpOpaqueScene, p + n * .03, reflected, normal, roughness);
        float missing = saturate(1 - traced.a);
        [branch]
        if (below && (ViewEffects & LC_WATER_BED) && missing > 0) {
            reflection = path.T * urpBedRadiance(Sampler0, p + n * .03, reflected, roughness, deepRadiance);
        }
        float3 composed = traced.rgb + missing * (path.S + reflection);
        reflection = lerp(urpThroughInterface(path, composed), reflection, smoothstep(48, 72, distance));
    }
    float3 h = urpSafeUnit(v + KeyDirectionStars.xyz);
    float nl = saturate(dot(normal, KeyDirectionStars.xyz));
    float spec = urpGgx(nl, max(.01, nv), saturate(dot(normal, h)), max(.105, roughness));
    float3 glitter = below ? 0 : sun * (nl * min(512, spec) * urpDielectric(saturate(dot(h, v)), eta));
    // The blend unit weights radiance by coverage. Specular light comes
    // from the interface itself, independently of the column's opacity.
    float3 color = lerp(body, reflection, saturate(fresnel / opacity)) + path.T * (glitter + lamps) / opacity;
    if (!basin && !below && foam + turbulence > 0) {
        float2 motion = flow * (2 + 4 * turbulence);
        float2 bubble = (fluid & URP_FALL) ? cascade : urpFlowNormal(q * 16, motion);
        float coverage = smoothstep(.22, .84, (foam + turbulence) * (.87 + bubble.x + bubble.y * .5));
        color = lerp(color, irradiance * .78, coverage * fade);
    }
    return path.S + color;
}
#endif
