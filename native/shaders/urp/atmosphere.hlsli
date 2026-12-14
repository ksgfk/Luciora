#ifndef LUCIORA_URP_ATMOSPHERE
#define LUCIORA_URP_ATMOSPHERE
#include "common/per_view.hlsli"
#include "urp/froxel.hlsli"
#include "urp/sky_chart.hlsli"
#include "urp/fog_transport.hlsli"
#include "urp/geometry.hlsli"
#include "urp/water_transfer.hlsli"
#include "urp/dome.hlsli"
#include "urp/transport.hlsli"

float3 urpPosition(float3 pixel) {
    float4 h = mul(InvViewProj, float4(pixel.xy * ViewportRect.zw * 2 - 1, pixel.z, 1));
    return h.xyz / max(1e-6, h.w);
}

float3 urpSafeUnit(float3 v) {
    return v * rsqrt(max(dot(v, v), 1e-18));
}

// Periodic integer hashing keeps noise stable when the camera crosses a block or the floating origin wraps.
float urpHash(int2 p) {
    uint2 u = uint2(p) & 255u;
    uint n = (u.x + 257u * u.y) * 747796405u + 2891336453u;
    uint v = ((n >> ((n >> 28u) + 4u)) ^ n) * 277803737u;
    return float((v >> 22u) ^ v) * (1.0 / 4294967296.0);
}

float urpNoise(float2 p) {
    int2 cell = int2(floor(p));
    float2 t = frac(p);
    t *= t * (3 - 2 * t);
    return lerp(lerp(urpHash(cell), urpHash(cell + int2(1, 0)), t.x),
                lerp(urpHash(cell + int2(0, 1)), urpHash(cell + 1), t.x), t.y);
}

float2 urpWorldXZ(float3 relative) {
    return float2(CameraBlock.xz & 32767) + CameraFraction.xz + relative.xz;
}

float urpCloudBase() {
    return max(280.0, CloudHeightWeatherStarBorder.x + 72.0);
}

float2 urpWind() {
    return WorldSeconds * float2(.009765625, .0048828125);
}

static const float URP_CLOUD_THICKNESS = 94;
static const float URP_CLOUD_TEXEL = 4;
static const float URP_CLOUD_RANGE = 2400;
static const float URP_CLOUD_MARCH = 615;

float2 urpCloudSegment(float3 ray, float limit) {
    float bottom = urpCloudBase() - (float(CameraBlock.y) + CameraFraction.y);
    float dy = (ray.y < 0 ? -1 : 1) * max(abs(ray.y), .0001);
    float2 slab = float2(bottom, bottom + URP_CLOUD_THICKNESS) / dy;
    return float2(max(0, min(slab.x, slab.y)), min(limit, max(slab.x, slab.y)));
}

float urpCloudLimit(float distance, float fade) {
    return lerp(min(distance, URP_CLOUD_RANGE), URP_CLOUD_RANGE, fade);
}

// The projection is an XZ plane through the middle of the cloud slab.
// Snap the map origin, not the receiver. The 32768 m world period is a
// whole number of texels as well as a whole period of the weather field.
float2 urpCloudSlope() {
    return KeyDirectionStars.xz / max(.035, KeyDirectionStars.y);
}

float2 urpCloudCenter() {
    float height = urpCloudBase() + .5 * URP_CLOUD_THICKNESS;
    return urpWorldXZ(0) + (height - (CameraBlock.y + CameraFraction.y)) * urpCloudSlope();
}

float2 urpCloudGridOrigin(float2 center) {
    return round(center / URP_CLOUD_TEXEL) * URP_CLOUD_TEXEL;
}

float urpCloudMass(float2 p) {
    float a = urpNoise(p);
    float b = urpNoise(float2(p.x + 2 * p.y, 2 * p.x - p.y) + 19.8);
    return .74 * a + .26 * b;
}

VK_BINDING(20, 0) Texture2D<float4> UrpCloudExtinction : register(t20, space0);

// RGBA holds optical depth above 0, 1/4, 1/2 and 3/4 of the slab.
// A receiver inside it sees only the part that is still sunward.
float urpCloudColumn(float4 optical, float height) {
    float q = saturate(height) * 4;
    float4 intervals = optical - float4(optical.yzw, 0);
    return dot(intervals, saturate(float4(1, 2, 3, 4) - q));
}

float urpCloudShade(float3 p) {
    if (WorldEnvironment != LC_SURFACE || !(WorldFlags & LC_WORLD_CLOUDS) || KeyDirectionStars.y <= .035) return 1;
    float h = (CameraBlock.y + CameraFraction.y + p.y - urpCloudBase()) / URP_CLOUD_THICKNESS;
    if (h >= 1) return 1;
    uint w, rows;
    UrpCloudExtinction.GetDimensions(w, rows);
    float2 center = urpCloudCenter();
    float2 delta = center - urpCloudGridOrigin(center) + (p.xz - p.y * urpCloudSlope());
    float2 uv = .5 + delta / (URP_CLOUD_TEXEL * float2(w, rows));
    float2 edge = abs(uv - .5);
    float fade = 1 - smoothstep(.44, .5, max(edge.x, edge.y));
    if (fade <= 0) return 1;
    float4 column = UrpCloudExtinction.SampleLevel(LinearClampSampler, uv, 0);
    float transmission = exp(-max(0, urpCloudColumn(column, h)));
    return lerp(1, transmission, fade * smoothstep(.035, .12, KeyDirectionStars.y));
}

#ifndef URP_LEGACY
VK_BINDING(11, 0) Texture2D<float4> UrpSkyView : register(t11, space0);
VK_BINDING(12, 0) Texture2D<float4> UrpAerialLut : register(t12, space0);
VK_BINDING(13, 0) Texture2D<float4> UrpFogVolume : register(t13, space0);

float4 urpFogSlice(uint slice, float2 coord) {
    if (slice == 0) return float4(0, 0, 0, 1);
    float2 xy = urpFogOrigin(slice - 1) + clamp(coord * URP_FOG_GRID.xy, .5, URP_FOG_GRID.xy - .5);
    return UrpFogVolume.SampleLevel(LinearClampSampler, xy / (8 * URP_FOG_GRID.xy), 0);
}

float4 urpVolumePath(float2 uv, float z) {
    if (FogStrength <= 0) return float4(0, 0, 0, 1);
    float level = min(64, urpFogCoordinate(z));
    float4 a = urpFogSlice(uint(level), uv);
    float4 b = urpFogSlice(min(64u, uint(level) + 1), uv);
    float4 fog = lerp(a, b, frac(level));
    float throughput = pow(max(.00001, fog.a), FogStrength);
    float energy = urpFogEnergy(fog.a, throughput, FogStrength);
    return float4(fog.rgb * energy, throughput);
}

float3 urpParticipatingMedia(float3 color, float2 uv, float z) {
    float4 path = urpVolumePath(uv, z);
    return path.rgb + path.a * color;
}

float4 urpPhysicalSky(float3 ray) {
    float azimuth = urpSkyLongitude(ray.xz, normalize(SolarDay.xz));
    uint2 size;
    UrpSkyView.GetDimensions(size.x, size.y);
    float2 uv = urpSkyUv(azimuth, ray.y, size);
    return UrpSkyView.SampleLevel(LinearClampSampler, uv, 0);
}

float2 urpAirCoord(uint slice, float2 uv) {
    return (uint2(slice & 7, slice >> 3) * 32 + clamp(uv * 32, .5, 31.5)) / 256;
}

void urpAirColumn(float3 p, float distance, out float3 transmitted, out float3 scattered) {
    float4 projected = mul(ViewProj, float4(p, 1));
    float2 uv = .5 + .5 * projected.xy / max(.001, projected.w);
    // Match the compressed terrestrial horizon to the view-distance fade.
    float range = max(48, WorldFogDistances.w);
    float km = distance * lerp(.001, HazeDensity.w / .026, saturate(distance / range));
    float level = 31 * sqrt(saturate(km / 32));
    float2 a = urpAirCoord(uint(level), uv), b = urpAirCoord(min(31u, uint(level) + 1), uv);
    float weight = frac(level);
    scattered = lerp(UrpAerialLut.SampleLevel(LinearClampSampler, a, 0).rgb,
                     UrpAerialLut.SampleLevel(LinearClampSampler, b, 0).rgb, weight);
    float2 halfImage = float2(0, .5);
    transmitted = lerp(UrpAerialLut.SampleLevel(LinearClampSampler, a + halfImage, 0).rgb,
                       UrpAerialLut.SampleLevel(LinearClampSampler, b + halfImage, 0).rgb, weight);
}
#endif

float3 urpBaseSky(float3 ray, out float contrast) {
    contrast = 1;
#ifndef URP_LEGACY
    if (WorldEnvironment == LC_SURFACE) {
        float4 sky = urpPhysicalSky(ray);
        contrast = sky.a;
        float alignment = saturate(dot(ray, CelestialFlash.xyz));
        float flash = CelestialFlash.w * (.11 + .59 * exp2(-6 * (1 - alignment)));
        return sky.rgb + flash * float3(1.46, 1.72, 2.35);
    }
    if (WorldEnvironment == LC_END)
        return UrpSkyView.SampleLevel(LinearClampSampler, urpEncodeNormal(ray), 0).rgb;
#endif
    float y = saturate(ray.y);
    float3 horizon = SkyHorizon.rgb;
    float mu = saturate(dot(ray, SolarDay.xyz));
    float dusk = LunarDusk.w;
    horizon *= lerp(1, lerp(float3(.50, .53, .84), float3(1.75, 1.17, .73), mu * mu), dusk);
    float3 base = lerp(horizon, SkyZenith.rgb, 1 - exp2(-5.45 * y));
    if (WorldEnvironment == LC_NETHER) {
        return lerp(HazeDensity.rgb, lerp(horizon, SkyZenith.rgb, smoothstep(-.5, .8, ray.y)), .54);
    }
    float3 light = lerp(float3(1, .74, .43), float3(1, .32, .069), dusk);
    float forward = exp2(-12 * (1 - mu)) * .34 + exp2(-95 * (1 - mu)) * .62;
    float glow = WorldEnvironment == LC_END ? 0 : smoothstep(-.16, .075, SolarDay.y);
    base += (1 - KeyLightRain.w) * light * (1.3 + dusk * 2) * forward * glow;
    return base;
}

float3 urpBaseSky(float3 ray) {
    float contrast;
    return urpBaseSky(ray, contrast);
}

float urpWaterAmbient(float3 ray) {
    return (.08 + EyeSky * (.24 + .98 * SolarDay.w) + NightVision) * (.74 + .56 * saturate(ray.y));
}

float3 urpWaterFog(float3 ray) {
    return urpWaterMedium(WaterTint, Turbidity).response * urpWaterAmbient(ray);
}

float urpEyeColumnWeight() {
    return (ViewEffects & LC_WATER_COLUMNS) ? smoothstep(URP_PORT_RADIUS, .18, SurfaceY) : 0;
}

UrpTransport urpEyeWater(float3 ray, float distance) {
    UrpWaterMedium water = urpWaterMedium(WaterTint, Turbidity);
    UrpTransport path;
    // Surface motion can wet the pupil while the voxel containing
    // its centre is dry. Use the port solution through that transition.
    float local = urpEyeColumnWeight();
#ifndef URP_LEGACY
    [branch]
    if (local > 0) {
        UrpWaterTransfer column = urpWetSegment(0, ray, distance, water, true);
        path.S = column.response * urpWaterAmbient(ray);
        path.T = column.through;
        if (local == 1) return path;
    } else
#endif
    {
        local = 0;
        path = (UrpTransport)0;
    }
    float3 through = exp(-(water.absorption + water.scattering) * distance);
    path.S = lerp(water.response * urpWaterAmbient(ray) * (1 - through), path.S, local);
    path.T = lerp(through, path.T, local);
    return path;
}

float3 urpAirFog(float3 ray) {
    if (WorldMedium == 2) return WorldFogColor.rgb;
    float3 haze = lerp(HazeDensity.rgb, urpBaseSky(ray), .13 + .87 * saturate(ray.y * 1.7));
    if (WorldEnvironment == LC_SURFACE) {
        float3 cavern = lerp(float3(.014, .021, .046), float3(.106, .058, .032), EyeBlock);
        haze = lerp(cavern, haze, saturate(smoothstep(.01, .70, EyeSky) + NightVision));
    }
    return haze;
}

// A camera inside a cave cannot see through the far wall even when the render distance is short.
float urpSkyCoverage(float3 p) {
    if (WorldMedium != 0 || WorldFogDistances.w <= 0 || WorldEnvironment == LC_NETHER) return 0;
    if (WorldEnvironment == LC_SURFACE && (EyeSky < .01 || !(WorldFlags & LC_WORLD_SKY))) return 0;
    return smoothstep(.74, 1, max(length(p.xz), abs(p.y)) / WorldFogDistances.w);
}

float urpMediumFraction(float3 p) {
    return WorldMedium == 1 && p.y > .001 && SurfaceY >= 0 ? saturate(SurfaceY / p.y) : 1;
}

#ifndef URP_LEGACY
float4 urpCameraVolume(float3 p) {
    float4 clip = mul(ViewProj, float4(p, 1));
    return urpVolumePath(.5 + .5 * clip.xy / max(.001, clip.w), clip.w * (urpAtInterface() ? 1 : urpMediumFraction(p)));
}
#endif

UrpTransport urpClearPath(float3 p, float visibility) {
    float distance = length(p);
    float3 ray = p / max(.001, distance);
    float radial = max(length(p.xz), abs(p.y));
    float end = WorldFogDistances.w;
    float edge = end > 0 ? smoothstep(.77 * end, end, radial) : 0;
    float environment = WorldFogDistances.y > 0 ?
        saturate((distance - WorldFogDistances.x) / max(.01, WorldFogDistances.y - WorldFogDistances.x)) : 0;
    float wet = WorldMedium == 1 ? 1 : 0;
    float fraction = urpMediumFraction(p);
    [branch]
    if (urpAtInterface()) {
        UrpPort port = urpPort(ray);
        wet = port.coverage;
        // Once outside the port, the nearest interface is the end of
        // the camera segment. Its refracted continuation is shaded separately.
        float slope = dot(ray, port.normal);
        float exitRange = URP_PORT_RADIUS - port.elevation / max(1e-5, slope);
        fraction = slope > 0 ? saturate(exitRange / max(.001, distance)) : 1;
    }
    float3 mist = urpAirFog(ray);
    float3 farSky = WorldMedium != 2 && (WorldEnvironment != LC_SURFACE || EyeSky > .01) ? urpBaseSky(ray) : mist;
    // Closed-form extinction along a segment through an exponential height field.
    float height = CameraBlock.y + CameraFraction.y - SeaLevel;
    float scale = .011 * p.y;
    float integral = abs(scale) < .002 ? 1 : (1 - exp2(clamp(-scale, -8, 8))) / (.693147 * scale);
    float column = clamp(exp2(clamp(-.011 * height, -8, 8)) * integral, .20, 2.4);
    float opticalDepth = HazeDensity.w * max(0, distance - 3) * (.19 + .81 * column) * smoothstep(0, 72, distance) * .67;
    if (WorldEnvironment == LC_NETHER || WorldEnvironment == LC_END) opticalDepth = HazeDensity.w * distance;
    if (WorldEnvironment == LC_NETHER) {
        float altitude = CameraBlock.y + CameraFraction.y + .64 * p.y - SeaLevel;
        float heat = exp2(-.105 * max(0, altitude));
        float2 strata = urpWorldXZ(p) / 64 + .024 * altitude;
        float ash = urpNoise(strata + urpWind() * 2);
        ash = .74 * ash + .26 * urpNoise(strata * 4 - urpWind() * 5);
        float3 smoke = lerp(HazeDensity.rgb, SkyZenith.rgb, smoothstep(3, 49, altitude + 13 * ash) * .82);
        float lavaGlow = heat * (.62 - .47 * (Climate.x + Climate.y) - .24 * Climate.z);
        mist = lerp(smoke, SkyHorizon.rgb, lavaGlow) * (.64 + .62 * ash);
        opticalDepth *= (.59 + .82 * ash) * smoothstep(0, 27, distance);
    }
    if (WorldMedium == 2) opticalDepth = 0;
    float3 transmission = exp2(-opticalDepth * float3(1.23, 1.04, .91));
    float opacity = saturate(environment * WorldFogColor.a);
    // Minecraft applies the eye's current underwater visibility distance
    // to the entire viewport. Keep the physical column while the dome is
    // split. Bring back the status-dependent range below the waterline.
    if (WorldMedium == 1 && (ViewEffects & LC_LENS))
        opacity *= smoothstep(URP_PORT_RADIUS, .18, SurfaceY);
    float3 scattering = mist * (1 - transmission);
#ifndef URP_LEGACY
    if (WorldEnvironment == LC_SURFACE && WorldMedium != 2 && wet < 1 && distance > 2) {
        float3 sunT, sunL;
        urpAirColumn(p, distance, sunT, sunL);
        float sky = smoothstep(.015, .68, EyeSky);
        transmission = lerp(transmission, sunT, sky);
        scattering = lerp(scattering, sunL, sky);
    }
#endif
    if (wet > 0) {
        float3 submerged = urpWaterFog(ray);
        UrpTransport columnPath = urpEyeWater(ray, distance * fraction);
        // The pupil straddles two paths. Average radiance, not concentration.
        transmission = lerp(transmission, columnPath.T, wet);
        scattering = lerp(scattering, columnPath.S, wet);
        mist = lerp(mist, submerged, wet);
        farSky = lerp(farSky, submerged, wet);
        opacity *= lerp(1, fraction, wet);
    }
    float coverage = visibility * (1 - edge);
    UrpTransport path;
    path.S = lerp(farSky, lerp(scattering, mist, opacity), coverage);
    path.T = transmission * ((1 - opacity) * coverage);
    return path;
}

UrpTransport urpCameraPath(float3 p, float visibility) {
    UrpTransport path = urpClearPath(p, visibility);
#if !defined(URP_LEGACY) && !defined(LC_GEOMETRY)
    // Packed terrain resolves the eye path once, after its last
    // lighting pass and after the depth hierarchy has clipped the volume.
    float4 volume = urpCameraVolume(p);
    path.S = volume.rgb + volume.a * path.S;
    path.T *= volume.a;
#endif
    return path;
}

float3 urpAerial(float3 color, float3 p, float visibility) {
    UrpTransport path = urpCameraPath(p, visibility);
    return path.S + path.T * color;
}

#endif
