#include "common/lc_target.hlsli"
#include "urp/particle_output.hlsli"
#include "urp/water_bed.hlsli"
#include "urp/scattering.hlsli"

struct Mote {
    float4 position : SV_Position;
    VK_LOCATION(0) float2 offset : TEXCOORD0;
    VK_LOCATION(1) nointerpolation float4 color : COLOR0;
};

// An additive scatterer contributes only the source term. The air and
// water along this path have already scattered into the opaque background.
float3 moteLight(float3 p, UrpAirSample air, bool water) {
    float3 ray = urpSafeUnit(p);
    float3 light = (air.sky * AmbientSky.rgb + NightVision) * URP_INV_4PI;
    float g = water ? .78 : .38;
    if (WorldEnvironment == LC_SURFACE && air.sky > 0) {
        float3 l = KeyDirectionStars.xyz;
        float3 entry = p;
        float3 beam = 1;
        if (water) beam = urpWaterBeam(p, urpColumnAt(p), l, entry);
        float3 visibility = urpShadow(entry, float3(0, 1, 0)) * urpCloudShade(entry);
        light += KeyLightRain.rgb * beam * visibility * (smoothstep(0, .35, air.sky) * urpHG(dot(l, ray), g));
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
            float3 visibility = urpLocalVisibility(i, source, p, d, 0, air.block);
            light += urpLightRadiance(source, r2) * visibility * urpHG(dot(ray, urpSafeUnit(d)), g);
        }
    }
    return light;
}

// Settle pollen and fireflies near the terrain. The support column is
// fixed for a grain's lifetime so a horizontal drift across a cliff edge
// cannot extinguish it. Keep free-floating cave spores independent.
float surfaceDensity(float3 center, float offset) {
    if (!(ViewEffects & LC_WORLD_VOLUME)) return 0;
    int3 cell = int3(round(urpGridPoint(center)));
    [loop]
    for (int i = 1; i <= 12; ++i) {
        cell.y--;
        float top = urpSolid(cell) ? 1 : 0;
        if (!top && (ViewEffects & LC_WATER_COLUMNS)) {
            uint slot = urpWaterSlot(uint3(cell));
            if (slot) top = urpLiquidTop(uint3(cell), slot);
        }
        if (top > 0) {
            float height = max(0, offset + i - top);
            // A four-metre mixing layer with a compact tail. At the
            // lower bound of the last seed the tail has already vanished.
            return exp(-height * .25) * (1 - smoothstep(6, 9, height));
        }
    }
    return 0;
}

// Each 4 m cell carries a stable seed. Choose the medium at the grain,
// not at the eye, so crossing a shoreline cannot replace a whole field.
[shader("vertex")]
Mote VSMain(uint vertex : SV_VertexID, uint instance : SV_InstanceID) {
    const float2 corners[] = {float2(-1, -1), float2(1, -1), float2(-1, 1),
                              float2(-1, 1), float2(1, -1), float2(1, 1)};
    Mote output = (Mote)0;
    output.position = float4(2, 2, 2, 1);
    int3 grid = int3(instance % 13, instance / 169, (instance / 13) % 13) - 6;
    int3 cell = (CameraBlock >> 2) + grid;
    int2 seed = cell.xz + cell.y * int2(37, 63);
    float h = urpHash(seed);
    float2 random = float2(urpHash(seed + 15), urpHash(seed - 38));
    float time = frac(WorldSeconds * (5.0 / 1024.0));
    bool ember = WorldEnvironment == LC_NETHER;
    bool end = WorldEnvironment == LC_END;
    float3 center = float3(cell * 4 - CameraBlock) - CameraFraction + 2;
    if (dot(center, center) > 27 * 27) return output;
    UrpAirSample origin = urpAirAt(center);
    bool ash = ember && random.x < origin.habitat.x;
    float speed = ember ? 37 : lerp(8, 12, origin.water);
    float age = frac(h + time * floor(speed * (1 + random.x)));
    float angle = 6.2831853 * (random.y + time * (13 + floor(random.x * 27)));
    float3 p = center - 2;
    p.xz += 4 * random + float2(sin(angle), cos(angle * 2.0 + h)) * (ember ? .36 : .67);
    p.y += 4 * ((ember && !ash) || end ? age : 1 - age);
    float4 clip = mul(ViewProj, float4(p, 1));
    if (clip.w <= 0 || any(abs(clip.xy) > clip.w * (1 + 80 * ViewportRect.zw))) return output;
    float distance = length(p);
    float visible = smoothstep(1, 3, distance) * (1 - smoothstep(13, 22, distance));
    visible *= smoothstep(0, .22, age) * (1 - smoothstep(.73, 1, age));
    if (WorldFlags & LC_WORLD_FEWER_MOTES) visible *= smoothstep(.62, .74, h);
    if (visible < .002) return output;
    float3 q = urpGridPoint(p);
    int3 voxel = int3(floor(q));
    if ((ViewEffects & LC_WORLD_VOLUME) && urpSolid(voxel)) return output;
    uint slot = (ViewEffects & LC_WATER_COLUMNS) ? urpWaterSlot(uint3(voxel)) : 0;
    float fill = slot ? urpLiquidTop(uint3(voxel), slot) : 0;
    float head = fill - frac(q.y);
    bool water = head > 0;
    UrpAirSample air = urpAirAt(p);
    float flicker = .5 + .5 * sin(angle * 3 + 17 * h);
    float radius = .048 + .042 * random.x;
    float2 scale = 1;
    float3 emitted = 0, scattering = 0;
    if (water) {
        float4 optics = urpWaterOptics(uint3(voxel), slot);
        scattering = lerp(float3(.67, .88, 1), float3(.87, .79, .50), optics.a);
        visible *= 1 - smoothstep(6, 15, distance);
        // Only exposed water has a free surface. Adjacent full cells
        // must not introduce a periodic fade every metre.
        if (fill < 1) visible *= smoothstep(0, radius, head);
    } else if (ember) {
        float heat = exp2(-.028 * max(0, CameraBlock.y + CameraFraction.y + p.y - SeaLevel));
        emitted = lerp(float3(3.4, .28, .009), float3(6.8, 2.09, .14), random.y) * (.42 + .58 * flicker);
        float3 wisp = lerp(float3(.04, 2.55, 2.38), float3(.19, .95, 4.1), air.habitat.y);
        emitted = lerp(emitted, wisp * (.5 + .87 * flicker), saturate(air.habitat.w + air.habitat.y));
        emitted = lerp(emitted, float3(3.3, .10, .48) * (.5 + flicker), air.habitat.z);
        scale.y = 1.2 + random.y;
        if (ash) {
            emitted = GroundBounce.rgb * heat;
            scattering = lerp(float3(.29, .25, .32), float3(.93, .84, .76), h);
            scale = 1.16;
        }
        visible *= .28 + .72 * heat;
    } else if (end) {
        emitted = lerp(float3(.41, .28, 2.4), float3(1.6, .39, 2.3), h) * flicker;
        visible *= .74;
    } else {
        float firefly = saturate(.18 + .72 * Climate.x + air.habitat.x + .25 * Climate.w) * KeyDirectionStars.w;
        float pollen = .14 + .38 * Climate.x + .54 * Climate.w + .28 * Climate.y;
        float sky = air.sky * (1 - air.habitat.w) * (1 - KeyLightRain.w) * (1 - .81 * Climate.z);
        if (sky > 0) sky *= surfaceDensity(center, p.y - center.y);
        float3 day = lerp(float3(1.52, 1.21, .52), float3(2.4, 1.13, 1.42), Climate.w);
        scattering = lerp(day, float3(.77, .94, 1), air.habitat.y) * (pollen * sky);
        emitted = float3(2.4, 3.3, .24) * firefly * saturate(flicker * 1.5 - .32) * sky;
        float spores = air.habitat.z * (1 - air.sky);
        emitted += float3(.12, 1.32, .54) * (spores * flicker * flicker);
        scattering += float3(.6, .98, .76) * spores;
        radius *= .86;
    }
    if (!any(emitted + scattering > 0)) return output;
    float3 rgb = emitted;
    [branch]
    if (any(scattering > 0)) rgb += scattering * moteLight(p, air, water);
    rgb *= urpCameraPath(p, 1).T;
    float2 uv = corners[vertex];
    float pixelRadius = clamp(.5 * abs(Proj[1][1]) * ViewportRect.y * radius / clip.w, 1.45, 17);
    clip.xy += uv * scale * pixelRadius * (2 * ViewportRect.zw) * clip.w;
    output.position = lcTargetClip(clip);
    output.offset = uv;
    output.color = float4(rgb, visible);
    return output;
}

[shader("pixel")]
UrpParticleOutput PSMain(Mote input) {
    float r2 = dot(input.offset, input.offset);
    float core = exp2(-24 * r2);
    float halo = .136 * exp2(-5.8 * r2);
    return urpParticle(float4(input.color.rgb * (core + halo) * input.color.a, 0));
}
