#ifndef LUCIORA_DIRECTIONAL_LIGHT
#define LUCIORA_DIRECTIONAL_LIGHT
#include "urp/atmosphere.hlsli"
#include "urp/shadow.hlsli"
#include "urp/brdf.hlsli"
#ifndef URP_LEGACY
#include "urp/water_column.hlsli"
#endif

// Both paths evaluate the same beam. Only the deferred receiver can
// test the complete opaque depth, including dynamic geometry.
float3 urpDirectional(UrpSurface surface, float3 p, float3 n, float sky, float selfShadow) {
    float3 l = KeyDirectionStars.xyz;
    if (selfShadow <= 0 || !any(KeyLightRain.rgb)) return 0;
    float directVisibility = WorldEnvironment == LC_SURFACE ? smoothstep(.43, 1, sky) : 1;
    float3 entry = p;
    float3 shadowNormal = n;
    float3 beam = 1;
#ifndef URP_LEGACY
    [branch]
    if (WorldEnvironment == LC_SURFACE && sky > 0 && ((ViewEffects & LC_WATER_COLUMNS) || WorldMedium == 1)) {
        // At an exact block face use the medium on the exposed side.
        UrpWaterColumn column = urpReceiverColumn(p + n * .005);
        if (column.depth > 0) {
            beam = urpWaterBeam(p + n * .005, column, l, entry);
            shadowNormal = lerp(n, float3(0, 1, 0), smoothstep(0, .125, entry.y - p.y));
            // Vanilla water removes one skylight level per cell. Preserve
            // the cave gate, but let the spectral path account for that loss.
            float entrance = saturate(sky + column.depth / 15);
            directVisibility = smoothstep(.43, 1, entrance) * smoothstep(0, .2, sky);
        }
    }
#endif
    if (directVisibility <= 0 || !any(beam)) return 0;
    float facing = dot(n, l);
    if (facing <= 0 && surface.transmission == 0) return 0;
#ifdef URP_LOCAL_CONTACT
    // The first segment ends at the water surface. From there on the
    // air-side cascades own visibility. Do not shadow the rear of a
    // thin sheet against the camera-facing side of that same sheet.
    // Use axial depth for pixel size so a transverse edge has the
    // same reach across the viewport. CSM takes over in the distance.
    float depth = mul(ViewProj, float4(p, 1)).w;
    if (depth < 48 && facing > 0 && WorldEnvironment != LC_NETHER) {
        float bias = max(.008, 1.3 * depth * ViewportRect.w);
        float extent = min(1.2, .25 + depth * .06);
        if (entry.y > p.y) extent = min(extent, length(entry - p));
        float3 origin = p + n * bias;
        float2 hit, slope;
        float3 crossing;
        if (extent > bias && urpTraceRay(DepthPyramid, origin, l * extent, max(.055, 2.5 * bias),
                                        URP_CONTACT_BUDGET, false, hit, crossing, slope)) {
            // Short rays supplement cascaded shadows. Fade
            // its weight to zero with zero derivative at the cutoff.
            float3 q = urpPosition(float3(crossing.xy * ViewportRect.xy, crossing.z));
            float3 path = q - origin;
            float range = smoothstep(0, 1, dot(path, path) / (extent * extent));
            directVisibility *= lerp(range, 1, smoothstep(24, 48, depth));
        }
    }
#endif
    float3 cloud = beam * urpCloudShade(entry) * urpShadow(entry, shadowNormal);
    float3 direct = KeyLightRain.rgb * urpDirect(surface, n, urpSafeUnit(-p), l);
    return direct * (directVisibility * cloud * selfShadow);
}
#endif
