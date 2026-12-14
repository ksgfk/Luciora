#pragma radray_keyword_group HISTORY "RESET" "BLEND" "RESET_DEPTH" "BLEND_DEPTH"
#define RESET 0
#define BLEND 1
#define RESET_DEPTH 2
#define BLEND_DEPTH 3
#include "urp/atmosphere.hlsli"
#include "urp/froxel.hlsli"
#include "urp/scattering.hlsli"
#include "urp/noise.hlsli"
#include "urp/water_column.hlsli"
#include "urp/shadow.hlsli"
#include "urp/point_shadow.hlsli"
#include "urp/clusters.hlsli"

VK_BINDING(0, 2) VK_IMAGE_FORMAT("rgba16f") RWTexture3D<float4> Scattering : register(u0, space2);
VK_BINDING(1, 2) Texture3D<float4> HistoryGrid : register(t1, space2);
#if HISTORY == RESET_DEPTH || HISTORY == BLEND_DEPTH
#include "urp/fog_depth.hlsli"
VK_BINDING(2, 2) Texture2D<float> Occluders : register(t2, space2);
groupshared uint VisibleSlices[4][8];
#endif
struct FogHistory {
    float3 translation;
    uint reset;
};
VK_PUSH_CONSTANT ConstantBuffer<FogHistory> History : register(b1);

float4 medium(float3 p, float3 ray, int size) {
    float altitude = CameraBlock.y + CameraFraction.y + p.y - SeaLevel;
    float2 xz = urpWorldXZ(p);
    float field = urpNoise(xz / 32 + urpWind() * 1.5 + altitude * .017);
    float detail = urpNoise(xz / 8 - urpWind() * 3 + altitude * .083);
    float turbulence = .5 + field * (.6 + .8 * detail);
    float low = exp2(-.054 * max(0, altitude));
    UrpAirSample air = urpAirAt(p);
    float outside = smoothstep(.0, .6, air.sky);
    float sigma = (.00032 + Rainfall * .0017 + (.0011 + Climate.x * .0042 + LunarDusk.w * .0024) * low) * turbulence;
    sigma += (1 - outside) * (.001 + Landscape.z * .0014);
    float3 albedo = float3(.93, .96, 1);
    float3 ambient = AmbientSky.rgb * outside * .52;
    float g = .54;
    if (WorldEnvironment == LC_NETHER) {
        float ash = Climate.z;
        sigma = (.004 + ash * .008 + low * .004) * turbulence;
        ambient = HazeDensity.rgb * (.6 + .4 * turbulence) + GroundBounce.rgb * low;
        outside = 0;
    } else if (WorldEnvironment == LC_END) {
        sigma = .0013 * turbulence;
        ambient = HazeDensity.rgb + SkyColorEndFlash.w * float3(1.8, .98, 2.8);
        outside = 1;
    }
    UrpWaterColumn column = urpReceiverColumn(p);
    float fraction = lerp(air.water, column.depth > 0 ? 1 : 0, urpColumnWeight(p));
    sigma *= air.density;
    albedo *= air.tint;
    ambient += air.block * air.block * float3(.16, .09, .04);
    if (fraction > 0) {
        float3 tint = column.depth > 0 ? column.tint : WaterTint;
        float sediment = column.depth > 0 ? column.turbidity : Turbidity;
        UrpWaterMedium water = urpWaterMedium(tint, sediment);
        g = lerp(g, .78, fraction);
        sigma = lerp(sigma, water.scattering.g * (1 - .78), fraction);
        albedo = lerp(albedo, water.scattering / max(.001, water.scattering.g), fraction);
        // A submerged observer already receives the diffuse return
        // on the eye column. Here only add directional and local sources.
        float resolved = WorldMedium == 1 ? urpEyeColumnWeight() : 0;
        ambient = lerp(ambient, water.response * AmbientSky.rgb * outside * (1 - resolved), fraction);
    }
    float3 light = ambient;
    if (outside > 0) {
        float3 entry = p;
        float3 l = KeyDirectionStars.xyz;
        float3 key = KeyLightRain.rgb;
        if (column.depth > 0) key *= urpWaterBeam(p, column, l, entry);
        key *= urpVolumeVisibility(entry, size) * urpCloudShade(entry);
        light += key * (outside * 3.14159265 * urpHG(dot(ray, l), g));
    }
    UrpLightCursor cursor = urpLightsAt(p, false);
    uint id;
    [loop]
    while (urpNextLight(cursor, id)) {
        UrpLight source = UrpLights[id];
        float3 d = urpLightVector(source, p);
        float r2 = dot(d, d);
        if (r2 >= source.radius * source.radius) continue;
        float3 l = d * rsqrt(max(.001, r2));
        float phase = urpHG(dot(ray, l), g);
        float3 shadow = urpPointVisibility(id, p, d, 0);
        light += urpLightRadiance(source, r2) * (phase * 3.14159265 * shadow);
    }
    // The status terms have their own extinction. Changing atmospheric
    // quality must not change the effective range of blindness.
    float status = urpSightExtinction() * smoothstep(.7, 1.7, length(p));
    float3 sourceTerm = light * albedo * sigma;
    if (WorldMedium == 1) sigma *= 1 - fraction * urpEyeColumnWeight();
    float scale = rcp(max(.01, FogStrength));
    if (Immersion == 2) {
        float snow = 1.42 * (.74 + .26 * turbulence) * scale;
        sourceTerm += snow * (.28 * AmbientSky.rgb + .72 * WorldFogColor.rgb);
        sigma += snow;
    } else if (Immersion == 1) {
        float lava = 1.2 * scale;
        sourceTerm += lava * float3(3.8, .28, .009);
        sigma += lava;
    }
    return float4(sourceTerm, sigma + status * scale);
}

[shader("compute")]
[numthreads(8, 4, 4)]
void CSMain(uint3 cell : SV_DispatchThreadID, uint3 local : SV_GroupThreadID) {
#if HISTORY == RESET_DEPTH || HISTORY == BLEND_DEPTH
    if (local.z == 0 && all(cell.xy < URP_FOG_GRID.xy))
        VisibleSlices[local.y][local.x] = urpFogSlices(urpFogDepth(Occluders, cell.xy), cell.xy);
    GroupMemoryBarrierWithGroupSync();
#endif
    if (any(cell >= URP_FOG_GRID)) return;
#if HISTORY == RESET_DEPTH || HISTORY == BLEND_DEPTH
    if (cell.z >= VisibleSlices[local.y][local.x]) {
        // A clipped sample must invalidate trilinear history after disocclusion.
        Scattering[cell] = float4(0, 0, 0, -65504);
        return;
    }
#endif
    uint w, h;
    UrpShadowMap.GetDimensions(w, h);
    float2 uv = (cell.xy + .5) / URP_FOG_GRID.xy;
    float3 ray = urpSafeUnit(urpPosition(float3(uv * ViewportRect.xy, .5)));
    float3 scale = ray / max(.01, -mul((float3x3)ViewRotation, ray).z);
    float jitter = urpBlueNoise(cell.xy, FrameIndex + 13 * cell.z);
    float3 p = scale * urpFogBoundary(cell.z + jitter);
    float4 value = medium(p, ray, int(w / 2));
#if HISTORY == BLEND || HISTORY == BLEND_DEPTH
    if (!History.reset) {
        float3 center = scale * urpFogBoundary(cell.z + .5);
        float4 prev = mul(PrevViewProj, float4(center + History.translation, 1));
        float3 coord = float3(.5 + .5 * prev.xy / max(.001, prev.w) + PreviousJitter * ViewportRect.zw, urpFogCoordinate(prev.w) / 64);
        if (all(coord > 0) && all(coord < 1)) {
            float4 old = HistoryGrid.SampleLevel(LinearClampSampler, coord, 0);
            float delta = dot(abs(value.rgb - old.rgb), 1) / (.0001 + dot(value.rgb + old.rgb, 1));
            if (old.a >= 0) value = lerp(value, old, .9 * (1 - smoothstep(.28, .86, delta)));
        }
    }
#endif
    Scattering[cell] = value;
}
