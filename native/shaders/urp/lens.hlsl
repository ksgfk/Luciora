#pragma radray_keyword_group HEAT "OFF" "ON"
#define OFF 0
#define ON 1
#include "urp/atmosphere.hlsli"
#include "urp/waves.hlsli"
#include "screen.hlsli"

VK_BINDING(0, 2) Texture2D<float4> Radiance : register(t0, space2);
VK_BINDING(1, 2) Texture2D<float> SceneDepth : register(t1, space2);
VK_BINDING(2, 2) Texture2D<float2> Heat : register(t2, space2);

[shader("vertex")]
ScreenPixel VSMain(uint vertex : SV_VertexID) {
    return screenVertex(vertex);
}

float3 urpDroplet(float2 aperture, float frequency, float age) {
    float2 grid = aperture * float2(frequency, frequency * .42);
    int2 cell = int2(floor(grid));
    float seed = urpHash(cell + int(frequency));
    float2 offset = float2(urpHash(cell + 57), urpHash(cell + 86));
    float radius = (.055 + .16 * seed) * sqrt(saturate(1 - age));
    float slide = age * age * (.24 + .47 * seed);
    float2 center = float2(.26 + .48 * offset.x, .16 + offset.y * .17 + slide);
    float2 w = frac(grid) - center;
    w.y *= 2.38;
    w.x -= .06 * sin(slide * 12 + seed * URP_TAU);
    float2 local = w / max(.0001, radius);
    float r2 = dot(local, local);
    float mask = (1 - smoothstep(.76, 1, r2)) * smoothstep(.45, .81, seed);
    // A spherical water cap in front of the entrance pupil. Tangential rays bend
    // more than the central one, without moving the surrounding image.
    float3 incidence = float3(0, 0, -1);
    float3 normal = float3(local, sqrt(saturate(1 - r2)));
    float2 bend = refract(incidence, normal, 1 / 1.333).xy;
    return float3(bend * (radius / frequency) * mask, mask);
}

float urpFrost(float2 aperture, float rim) {
    float2 p = aperture * 22;
    int2 cell = int2(floor(p));
    float ridge = 0;
    [unroll]
    for (int i = -1; i <= 1; ++i) {
        [unroll]
        for (int j = -1; j <= 1; ++j) {
            int2 id = cell + int2(i, j);
            float2 delta = p - id - float2(urpHash(id), urpHash(id + 37));
            float angle = atan2(delta.y, delta.x) + urpHash(id + 17);
            float arm = abs(sin(3 * angle)) * length(delta);
            ridge = max(ridge, exp2(-42 * arm) * (1 - smoothstep(.1, .65, length(delta))));
        }
    }
    return saturate(rim * (.68 + 1.8 * ridge));
}

[shader("pixel")]
float4 PSMain(ScreenPixel input) : SV_Target0 {
    uint width, height;
    Radiance.GetDimensions(width, height);
    float2 uv = input.position.xy / float2(width, height);
    float2 aspect = float2(float(width) / height, 1);
    float2 aperture = uv * aspect;
    float2 offset = 0;
#if HEAT == ON
    float2 gradient = Heat.SampleLevel(LinearClampSampler, uv, 0);
    offset += clamp(gradient, -1, 1) * .003 / aspect;
#endif
    float drop = 0;
    if ((ViewEffects & LC_LENS) && LensWater > 0) {
        float3 cap = urpDroplet(aperture, 13, 1 - LensWater);
        cap += urpDroplet(aperture + .44, 29, 1 - LensWater);
        offset += cap.xy / aspect;
        drop = saturate(cap.z) * LensWater;
    }
    float2 ndc = uv * 2 - 1;
    float rim = smoothstep(.51, 1.32, length(ndc));
    float3 ray = urpSafeUnit(urpPosition(float3(uv * ViewportRect.xy, .5)));
    float contact = 0;
    float2 footprint = 0;
    if (urpAtInterface()) {
        UrpPort port = urpPort(ray);
        // Capillary curvature decays over sqrt(sigma / (rho g)). Resolve
        // the angular spread of the pupil on the actual camera projection.
        float height = port.elevation / URP_CAPILLARY;
        float slope = exp(-abs(height));
        float3 tangent = port.normal - dot(port.normal, ray) * ray;
        float bend = (1 - 1 / 1.333) * slope;
        float3 deflected = ray + tangent * (height * bend);
        float4 h = mul(ViewProj, float4(deflected, 0));
        offset += h.xy * (.5 / max(1e-4, h.w)) + .5 - uv;
        contact = slope * dot(tangent, tangent);
        float4 delta = mul(ViewProj, float4(tangent, 0));
        footprint = .5 * (delta.xy - ndc * delta.w) * (URP_CAPILLARY / URP_PORT_RADIUS) * (slope / max(.001, h.w));
    }
    float4 source = Radiance.SampleLevel(LinearClampSampler, uv + offset, 0);
    float depth = SceneDepth.Load(int3(int2(uv * ViewportRect.xy), 0));
    float distance = depth > 0 ? length(urpPosition(float3(uv * ViewportRect.xy, depth))) : 256;
    if (contact > .01) {
        // Binomial quadrature across the defocused boundary.
        float3 pair = Radiance.SampleLevel(LinearClampSampler, uv + offset + footprint, 0).rgb;
        pair += Radiance.SampleLevel(LinearClampSampler, uv + offset - footprint, 0).rgb;
        float3 inner = Radiance.SampleLevel(LinearClampSampler, uv + offset + .5 * footprint, 0).rgb;
        inner += Radiance.SampleLevel(LinearClampSampler, uv + offset - .5 * footprint, 0).rgb;
        source.rgb = (pair + 4 * inner + 6 * source.rgb) / 16;
    }
    if (contact > 0 || drop > 0) {
        float3 glint = AmbientSky.rgb + KeyLightRain.rgb * pow(saturate(dot(ray, KeyDirectionStars.xyz)), 12);
        source.rgb = lerp(source.rgb, glint, saturate(.19 * contact + .035 * drop));
    }
    float extinction = urpSightExtinction() * (FogStrength > 0 ? rim : 1 + rim);
    if (extinction > 0) source.rgb *= exp(-extinction * max(0, distance - (1 - rim) * 1.2));
    if (Immersion == 2) {
        float frost = urpFrost(aperture, rim);
        float2 dx = float2(3.0 / width, 0), dy = float2(0, 3.0 / height);
        float3 scatter = Radiance.SampleLevel(LinearClampSampler, uv + dx, 0).rgb;
        scatter += Radiance.SampleLevel(LinearClampSampler, uv - dx, 0).rgb;
        scatter += Radiance.SampleLevel(LinearClampSampler, uv + dy, 0).rgb;
        scatter += Radiance.SampleLevel(LinearClampSampler, uv - dy, 0).rgb;
        source.rgb = lerp(source.rgb, .12 * scatter + .52 * float3(.75, .89, 1), frost);
    }
    if (Immersion == 1) source.rgb = lerp(float3(3.8, .28, .009), source.rgb, exp(-distance * (FogStrength > 0 ? rim : 1.2 + rim)));
    return source;
}
