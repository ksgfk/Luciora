#ifndef LUCIORA_URP_SKY_RADIANCE
#define LUCIORA_URP_SKY_RADIANCE
#include "urp/atmosphere.hlsli"
#include "urp/celestial_disc.hlsli"

// Invert the tilted orbit used by the solar and lunar light rig. Both
// magnitude classes and the galactic plane share a single celestial frame.
float3 stellarFrame(float3 ray) {
    float2 meridian = float2(ray.x, .8660254 * ray.y - .5 * ray.z);
    float pole = .5 * ray.y + .8660254 * ray.z;
    float s, c;
    sincos(SunMoonStarAnglesRainBrightness.z, s, c);
    return float3(dot(meridian, float2(c, s)), pole, dot(meridian, float2(-s, c)));
}

float3 stellarChart(float3 ray, float hemisphere, float variance, float band) {
    // Lambert azimuthal equal area. Use two overlapping charts so the
    // sampling density is constant per steradian all the way to both poles.
    float2 uv = ray.xz * sqrt(2 / max(.5, 1 + hemisphere * ray.y));
    const float density = 52;
    float2 p = uv * density;
    int2 cell = int2(floor(p));
    int2 seed = cell + (hemisphere > 0 ? 0 : int2(97, 141));
    float h = urpHash(seed);
    float probability = .084 + .124 * band;
    if (h >= probability) return 0;
    float2 location = .2 + .6 * float2(urpHash(seed + 17), urpHash(seed - 93));
    float2 delta = (frac(p) - location) / density;
    // Pull the spherical distance metric back through the chart. The
    // Gaussian pixel footprint has the second moment of a box filter.
    float scale = 1 - .25 * dot(uv, uv);
    float radial = dot(delta, uv);
    float d2 = scale * dot(delta, delta) + (.25 + .25 / scale) * radial * radial;
    float magnitude = h / probability;
    float sigma = lerp(.0011, .00034, magnitude);
    float width = sigma * sigma + variance;
    float glow = exp(-.5 * d2 / width) * (sigma * sigma / width);
    float intensity = exp2(2 - 5 * magnitude);
    float hue = urpHash(seed - 4);
    float3 spectrum = hue < .5 ? lerp(float3(1, .48, .19), 1, hue * 2) : lerp(1, float3(.46, .68, 1), hue * 2 - 1);
    float clock = frac(WorldSeconds * (5.0 / 1024));
    float scintillation = sin(6.2831853 * (clock * (143 + floor(172 * hue)) + location.x));
    return spectrum * (glow * intensity * (1 + .18 * scintillation));
}

float3 stars(float3 ray, float variance) {
    float3 axis = stellarFrame(ray);
    const float3 normal = normalize(float3(.55, .33, .77));
    float latitude = dot(normal, axis);
    float band = exp2(-96 * latitude * latitude);
    float2 uv = float2(axis.x + axis.z, axis.y - axis.z);
    float dust = urpNoise(uv * 8) * urpNoise(uv * 21 + 3.1);
    float3 gas = float3(.23, .18, .57) * dust * band;
    float blend = smoothstep(-.18, .18, axis.y);
    float3 light = 0;
    if (blend > 0) light += blend * stellarChart(axis, 1, variance, band);
    if (blend < 1) light += (1 - blend) * stellarChart(axis, -1, variance, band);
    return (light + gas) * KeyDirectionStars.w;
}

float3 moonDisk(float3 sky, float3 ray) {
    float3 moon = LunarDusk.xyz;
    float m = saturate(dot(ray, moon));
    float3 right = urpSafeUnit(cross(moon, float3(0, 0, 1)));
    float2 p = float2(dot(ray, right), dot(ray, cross(right, moon))) / URP_MOON_RADIUS;
    float r2 = dot(p, p);
    if (r2 < 1.10 && m > 0) {
        float phase = MoonPhase * 6.2831853;
        float cosine = saturate(cos(phase) * sqrt(saturate(1 - r2)) - sin(phase) * p.x);
        float maria = .78 + .22 * urpNoise(p * 2.56);
        // Mean cosine across the full disk is 2/3.
        float3 body = float3(2.8, 3.7, 4.9) * (1.5 * cosine * maria);
        sky = lerp(sky, body * (1 - KeyLightRain.w), 1 - smoothstep(.93, 1.06, r2));
    }
    return sky;
}

// The ribbon follows a closed path in azimuth. Warping before extrusion keeps its vertical filaments continuous.
float3 aurora(float3 ray, float polar) {
    if (ray.y < .018 || ray.y > .96) return 0;
    float2 azimuth = ray.xz * rsqrt(max(.0001, dot(ray.xz, ray.xz)));
    float2 drift = urpWind();
    float3 sum = 0;
    [unroll]
    for (int layer = 0; layer < 2; ++layer) {
        float2 arc = azimuth * (1.76 + layer * .55) + float2(31, 59) * layer + drift;
        float region = urpNoise(arc);
        float wave = urpNoise(arc * 2 + 11.2);
        float fold = urpNoise(arc * 5 + 4 * region - drift);
        float band = .155 + .175 * layer + .26 * region + .125 * wave + .048 * fold - polar * .084;
        float h = ray.y - band;
        float2 q = arc + .34 * wave + .09 * fold + float2(.07, -.11) * h;
        float fine = urpNoise(q * 94 + 2 * drift);
        float ribbons = .23 + .51 * urpNoise(q * 23) + .26 * fine;
        float extent = .64 + .61 * (1 - wave) + .59 * fine;
        float sheet = smoothstep(-.028, .009, h) * exp2(-abs(h) * 15 / extent);
        float rim = exp2(-86 * abs(h)) * (.36 + .64 * fold);
        float3 base = lerp(float3(.50, .061, .88), float3(.012, .83, .53), polar);
        float3 tip = lerp(float3(.057, .37, .87), float3(.35, .23, .91), polar);
        float3 color = lerp(base, tip, smoothstep(-.018, .12, h));
        sum += (sheet * color + rim * base * .63) * ribbons * (.58 + .79 * region) / (1 + .82 * layer);
    }
    return sum * smoothstep(.04, .20, ray.y) * (1 - smoothstep(.74, .96, ray.y));
}

float3 endSky(float3 sky, float3 ray) {
    float2 uv = ray.xz / max(.4, 1 + ray.y);
    float2 flow = urpWind();
    float mist = urpNoise(uv * 4 + flow) * .59 + urpNoise(uv * 11 - flow) * .28 + urpNoise(uv * 34) * .13;
    float alignment = saturate(dot(ray, CelestialFlash.xyz));
    float flare = exp2(-28 * (1 - alignment));
    sky += CelestialFlash.w * flare * float3(4.4, 2.74, 1.12) * (.8 + 2 * mist);
    sky += aurora(ray, 0);
    float3 axis = SolarDay.xyz;
    float r = length(ray - axis);
    if (r < .74) {
        float3 right = urpSafeUnit(cross(axis, float3(0, 1, 0)));
        float2 p = float2(dot(ray, right), dot(ray, cross(axis, right)));
        float2 radial = p / max(.001, length(p));
        float filaments = urpNoise(radial * 14 + flow * 2) * .66 + urpNoise(radial * 39 - flow) * .34;
        float d = abs(r - .106);
        float fringe = (.4 + 1.5 * filaments) * exp2(-d * (14 + 26 * (1 - filaments)));
        float3 corona = lerp(float3(.35, .11, 1.58), float3(1.31, .36, .85), .5 + .5 * radial.y);
        sky += corona * (fringe + .32 * exp2(-d * 9)) * (1 - smoothstep(.52, .74, r));
        float3 disk = lerp(float3(.002, .0007, .012), float3(.042, .008, .11), saturate(r * 8 + .15 * mist));
        sky = lerp(disk, sky, smoothstep(.102, .107, r));
        sky += float3(4.5, 3.1, 7.2) * (1 - smoothstep(.0007, .004, d));
        sky += float3(1.8, .63, 2.8) * exp2(-110 * length(p - float2(.081, .069)));
    }
    return sky;
}

float3 urpSkyRadiance(float3 ray, bool solarDisk = true, float solidAngle = 0) {
    float contrast;
    float3 sky = urpBaseSky(ray, contrast);
    if (WorldEnvironment == LC_NETHER) {
        float2 uv = ray.xz / max(.16, 1 + ray.y);
        float plume = urpNoise(uv * 4 + urpWind()) * urpNoise(uv * 15 + 21.4);
        return sky * (.57 + plume) + .38 * HazeDensity.rgb;
    }
    if (solidAngle == 0) {
        float cosine = saturate(-mul((float3x3)ViewRotation, ray).z);
        solidAngle = 4 * ViewportRect.z * ViewportRect.w * cosine * cosine * cosine / abs(Proj[0][0] * Proj[1][1]);
    }
    float3 beyond = 0;
    [branch]
    if (KeyDirectionStars.w * contrast > .001) beyond += stars(ray, solidAngle / 12) * contrast;
    if (WorldEnvironment == LC_END) return endSky(sky + beyond * smoothstep(-.04, .28, ray.y), ray);
    if (!(WorldFlags & LC_WORLD_SKY) && WorldMedium != 1) return WorldFogColor.rgb;
    uint2 size;
    UrpSkyView.GetDimensions(size.x, size.y);
    float4 air = UrpSkyView.SampleLevel(LinearClampSampler, urpSkyRow(ray.y, size), 0);
    float width = max(.0001, .5 * sqrt(solidAngle));
    float visible = smoothstep(air.w - width, air.w + width, ray.y);
    if (visible <= 0) return sky;
    float polar = KeyDirectionStars.w * Climate.z * contrast;
    if (polar > .001) beyond += aurora(ray, 1) * polar;
    // Occlusion by the lunar disk happens outside the atmosphere. The
    // near-side scattering and airglow therefore survive even at new moon.
    if (LunarDusk.y > -.24) beyond = moonDisk(beyond, ray);
    float radius = urpSunRadius();
    float disc = 1 - smoothstep(radius - width, radius + width, length(ray - SolarDay.xyz));
    if (solarDisk) beyond += disc * URP_SOLAR_SPECTRUM * (1 - KeyLightRain.w);
    return sky + air.rgb * visible * beyond;
}

#endif
