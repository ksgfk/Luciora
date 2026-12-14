#ifndef LUCIORA_URP_SURFACE
#define LUCIORA_URP_SURFACE
#include "urp/atmosphere.hlsli"
#include "urp/shadow.hlsli"
#include "urp/brdf.hlsli"
#include "urp/waves.hlsli"
#ifndef LC_GEOMETRY
#include "urp/directional.hlsli"
#endif
#ifdef URP_ACTOR
#include "urp/probe.hlsli"
#endif
#ifdef LC_GEOMETRY
#include "urp/geometry.hlsli"
#include "urp/surface_channels.hlsli"
#endif
#if defined(URP_PACKED_SURFACE) && !defined(LC_INTRINSIC)
#include "urp/labpbr.hlsli"
#endif
#include "urp/dielectric.hlsli"
#include "urp/crystal.hlsli"

float3 urpNormal(float3 p) {
    float3 n = urpSafeUnit(cross(ddx_fine(p), ddy_fine(p)));
    return dot(n, p) > 0 ? -n : n;
}

float3 urpEmission(uint material, float3 albedo, float3 p, uint fluid) {
    uint kind = material & 255;
    if (kind == URP_LAVA) {
        float y = CameraBlock.y + CameraFraction.y + p.y;
        float2 q = urpWorldXZ(p) + y * float2(.84, -.39);
        float2 flow = urpFlow(fluid) - ((fluid & URP_FALL) ? float2(.84, -.39) : 0);
        float time = frac(WorldSeconds * (5.0 / 1024));
        float2 drift = round(128 * flow) * (time * 2);
        float crust = urpNoise(q * .5 - drift + 4 * urpWind());
        float stress = urpNoise(q - drift * 2 + crust * 2.4 - 3 * urpWind());
        float fracture = exp2(-15 * abs(crust - stress)) * (1 - smoothstep(20, 85, length(p)));
        float liquid = smoothstep(.12, .84, .78 * albedo.g + .38 * stress + .28 * crust);
        float heat = saturate(liquid * .8 + fracture * .59);
        // Planck radiance at the three band centres relative to 650 nm at 1500 K.
        float temperature = lerp(1030, 1510, heat) + 170 * fracture;
        float3 lambda = float3(650, 555, 460);
        float3 radiance = pow(650 / lambda, 5) * exp(14387769.0 * (1.0 / (650 * 1500) - 1 / (lambda * temperature)));
        return 5.2 * radiance;
    }
    float power = ((material >> 12) & 15) / 15.0;
    float peak = max(albedo.r, max(albedo.g, albedo.b));
    if (kind == URP_WIRE) return albedo * float3(2.5, .55, .35) * power * power;
    if (kind == URP_AMETHYST) return albedo * (.46 * smoothstep(.45, .95, albedo.b) * saturate(albedo.b - albedo.g));
    if (kind == URP_SCULK || kind == URP_HEART || kind == URP_FIREFLY || kind == URP_LICHEN) {
        float phase = dot(urpWorldXZ(p), float2(.43, .27)) + p.y + CameraFraction.y + CameraBlock.y;
        float pulse = .65 + .35 * sin(WorldSeconds * 2 + phase);
        float intensity = kind == URP_SCULK ? (1 + power * 5) * smoothstep(.08, .45, albedo.g - albedo.r) :
                          kind == URP_HEART ? (5 * power) * smoothstep(.08, .45, albedo.r - albedo.g) :
                          kind == URP_FIREFLY ? 7 * smoothstep(.36, .88, albedo.g) : 2 * smoothstep(.08, .42, peak);
        return albedo * (intensity * pulse);
    }
    return albedo * (power * power * 5 * smoothstep(.14, .78, peak));
}

#if !defined(URP_LEGACY) && !defined(LC_GEOMETRY)
#include "urp/local.hlsli"
#endif

float3 urpEnvironmentRadiance(float3 direction, float roughness, float sky, float3 ambient, float visibility) {
#ifdef URP_ACTOR
    if ((ViewEffects & LC_SSR) && urpReflects(roughness))
        return urpProbe(direction, roughness, sky);
#endif
    return lerp(ambient, urpBaseSky(direction), saturate(direction.y) * (1 - roughness)) * visibility;
}

float3 urpShade(UrpSurface surface, float3 p, float3 n, float2 light, float3 lightmap, float character, float selfShadow = 1) {
    float sky = saturate(light.y);
    float block = saturate(light.x);
    float ambientVisibility = sky * (.30 + .70 * sky);
    if (WorldEnvironment != LC_SURFACE) ambientVisibility = 1;
    float facingSky = saturate(.54 + .46 * n.y);
    float3 ambient = lerp(GroundBounce.rgb, AmbientSky.rgb, facingSky) * .83;
    float3 opposite = lerp(GroundBounce.rgb, AmbientSky.rgb, .54 - .46 * n.y) * .83;
    float3 indirect = lerp(ambient, opposite, surface.transmission) * ambientVisibility;
    float3 v = urpSafeUnit(-p);
    float nv = saturate(dot(n, v));
    UrpResponse response = urpResponse(surface, nv);
    float3 reflected = reflect(-v, n);
    // Preserve the game lightmap's response to darkness, lightning, brightness and night vision.
    float3 lamp = WorldEnvironment == LC_NETHER ? float3(.90, .49, .29) : float3(1.74, .85, .34);
    float3 local = lamp * block * block * (.34 + .66 * block) * (LightCount > 0 ? .37 : 1);
    float3 fill = (1 - .76 * ambientVisibility) * (.023 + .028 * lightmap);
    float3 total = (indirect + local + fill + lightmap * (.095 + .065 * character)) * surface.occlusion;
    float luminance = dot(total, float3(.2126, .7152, .0722));
    total *= 1 + NightVision * rsqrt(.025 + luminance);
    if (WorldMedium == 2) total = min(total, lightmap * 1.2 + .02);
    float3 base = response.diffuse * total;
    bool screen = false;
#ifdef LC_GEOMETRY
    screen = (ViewEffects & LC_SSR) != 0;
#endif
    float3 specular = 0;
    if (!screen || !urpReflects(surface.roughness))
        specular = response.base * urpEnvironmentRadiance(reflected, surface.roughness, sky, ambient, ambientVisibility);
    if (!screen && response.coat > 0)
        specular += response.coat * urpEnvironmentRadiance(reflected, URP_COAT_WIDTH, sky, ambient, ambientVisibility);
    specular *= surface.occlusion;
#if !defined(URP_LEGACY) && !defined(LC_GEOMETRY)
    base += urpClusterLighting(p, n, surface, block);
#endif
#ifndef LC_GEOMETRY
    base += urpDirectional(surface, p, n, sky, selfShadow);
#endif
    return base + specular;
}

float3 urpTerrain(float3 albedo, uint material, float3 normal, float3 p, float2 light, float3 lightmap,
                  float brightness, float visibility, bool translucent
#ifdef URP_PACKED_SURFACE
                  , uint fluid, float3 tint
#ifndef LC_INTRINSIC
                  , UrpRelief relief
#endif
#endif
#ifdef URP_SCREEN_WATER
                  , UrpBoundary boundary
#endif
#ifdef LC_GEOMETRY
                  , out float4 shading, out float4 baseReflectance, out float2 surfaceDistance
#endif
) {
#ifndef URP_PACKED_SURFACE
    uint fluid = 0;
    float3 tint = 1;
#endif
    float3 n = urpSafeUnit(normal);
    if (dot(n, p) > 0) n = -n;
    uint weather = (material >> 22) & 3;
    float2 ground = urpWorldXZ(p);
    float wet = weather == 1 ? lerp(Wetness, Rainfall, .2) * saturate(n.y) : 0;
    float frost = weather == 2 ? saturate(n.y) * Wetness : 0;
    float puddle = 0;
    if (wet > .01 && n.y > .95 && (material & 255) != URP_WATER && (material >> 24)) {
        // Heightmap topology is measured at the shared vertices, whereas
        // unresolved depressions vary within a block. A spill edge has no head.
        float4 retention = float4((material >> uint4(24, 26, 28, 30)) & 3);
        float2 cell = frac(ground);
        float2 banks = lerp(retention.xz, retention.yw, cell.x);
        float head = Wetness * lerp(banks.x, banks.y, cell.y);
        float reliefHeight = lerp(urpNoise(ground * .5), urpNoise(ground * 2), .25);
        float film = head - (reliefHeight + .5);
        puddle = smoothstep(-.1, .1, film);
        float2 tile = ground * 2;
        float2 ripple = urpRing(tile, urpHash(int2(floor(tile))), frac(WorldSeconds * (5.0 / 1024)));
        n = urpSafeUnit(n + float3(ripple.x, 0, ripple.y) * (.14 * puddle * Rainfall));
    }
    wet *= .58 + .42 * puddle;
    if (frost > 0) albedo = lerp(albedo, float3(.79, .89, .96), frost * .28);
    if ((material & 255) == URP_ICE && !(material & 0x30000))
        albedo = lerp(albedo, float3(.82, .92, 1), urpIceFissure(p, n));
    UrpSurface surface = urpIntrinsic(material, albedo, brightness, wet);
    if ((material & 255) == URP_ORE && (fluid & 0x80000000u)) {
        urpOptics(surface, 246 + uint(round(8 * urpMineral(albedo, fluid))));
        surface.roughness = lerp(lerp(.90, .31, surface.metal), .16, wet);
    }
    // Unresolved high-contrast texture detail widens the specular lobe.
    // This filters roughness only. The geometric normal stays in the mesh.
    float luminance = dot(albedo, float3(.2126, .7152, .0722));
    float2 gradient = float2(ddx_fine(luminance), ddy_fine(luminance));
    float variance = dot(gradient, gradient) / 12;
    surface.roughness = sqrt(saturate(surface.roughness * surface.roughness + variance));
    if ((material & 255) == URP_LAVA) {
        // A hot basalt skin reflects little diffuse light. Thermal emission is added separately.
        surface.albedo = float3(.045, .032, .026) * (.3 + albedo.r);
        surface.roughness = .81;
    }
    [branch]
    if ((material & 255) == URP_AMETHYST && !(material & 0x30000)) urpAmethyst(surface, material, fluid, p, n);
    float selfShadow = 1;
    float3 emission = urpEmission(material, albedo, p, fluid);
#if defined(URP_PACKED_SURFACE) && !defined(LC_INTRINSIC)
    if (material & 0x10000) {
        n = relief.normal;
        surface.occlusion *= relief.ao;
        selfShadow = relief.shadow;
    }
    if (material & 0x20000) {
        surface = urpIntrinsic(material, albedo, surface.occlusion, 0);
        urpSpecular(surface, relief.specular, wet);
        emission = relief.specular.a < 255 ? albedo * (relief.specular.a / 254 * 5) : 0;
    }
    // Unresolved normal variance widens the GGX distribution in slope space.
    if (relief.variance > 0) {
        float alpha = surface.roughness * surface.roughness;
        surface.roughness = sqrt(sqrt(saturate(alpha * alpha + relief.variance)));
    }
#endif
    // The air/water interface covers both intrinsic and resource-pack materials.
    surface.roughness = lerp(surface.roughness, .085, puddle);
    surface.coat = max(surface.coat, puddle);
    if (frost > 0) {
        // A porous, rough ice layer damps the sharp specular lobe below it.
        surface.roughness = lerp(surface.roughness, .83, frost);
        surface.coat *= 1 - frost;
        surface.sheen = max(surface.sheen, urpFrostSheen(n.y, Wetness));
    }
#ifdef LC_GEOMETRY
    shading = float4(urpStoreNormal(n), surface.roughness, saturate(light.y));
    baseReflectance = float4(sqrt(saturate(surface.albedo)), surface.optics / 255.0);
    surfaceDistance = float2(length(p), urpPackChannels(surface, light.x, material));
#endif
#ifdef URP_SCREEN_WATER
    if (translucent && (material & 255) == URP_WATER)
        return urpWater(p, n, light, tint, material, fluid, boundary.opacity, urpCameraPath(p, visibility));
#endif
    float3 color = urpShade(surface, p, n, light, lightmap, 0, selfShadow);
#ifdef URP_SCREEN_WATER
    if (translucent && boundary.opacity > 0)
        return urpSlabRadiance(boundary, surface, color + emission, p, n, light.y, urpCameraPath(p, visibility));
#endif
    if ((material & 255) == URP_WATER && (fluid & URP_BASIN)) {
        UrpWaterMedium water = urpWaterMedium(sqrt(saturate(tint)), (material >> 24) / 255.0);
        float depth = max(.05, ((fluid >> 16) & 255) / 255.0 - .25);
        float3 view = urpSafeUnit(-p);
        float cosine = saturate(dot(n, view));
        float3 reflection = urpBaseSky(reflect(-view, n)) * light.y;
        float3 volume = urpWaterPath(water, depth / max(.15, cosine), color, AmbientSky.rgb);
        color = lerp(volume, reflection, urpDielectric(cosine, 1 / 1.333));
    }
    color += emission;
#ifdef LC_GEOMETRY
    return color;
#else
    return urpAerial(color, p, visibility);
#endif
}
#endif
