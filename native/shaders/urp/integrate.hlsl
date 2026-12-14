#include "urp/radiance.hlsli"
#include "screen.hlsli"
#include "urp/history_lookup.hlsli"

VK_BINDING(0, 2) Texture2D<float> DepthPyramid : register(t0, space2);
VK_BINDING(1, 2) Texture2D<float4> SceneColor : register(t1, space2);
VK_BINDING(2, 2) Texture2D<float4> Irradiance : register(t2, space2);
VK_BINDING(3, 2) Texture2D<float4> Visibility : register(t3, space2);
VK_BINDING(4, 2) Texture2D<float4> Shading : register(t4, space2);
VK_BINDING(5, 2) Texture2D<float4> BaseReflectance : register(t5, space2);
VK_BINDING(6, 2) Texture2D<float2> SurfaceDistance : register(t6, space2);
VK_BINDING(7, 2) Texture2D<float4> Reflections : register(t7, space2);

float3 specularRadiance(int2 pixel, float distance, float roughness, float3 n) {
    float3 sum = 0;
    float weight = 0;
    float spread = smoothstep(.10, .46, roughness);
    [unroll]
    for (int y = -1; y <= 1; ++y) {
        [unroll]
        for (int x = -1; x <= 1; ++x) {
            int2 q = clamp(pixel + int2(x, y), 0, int2(ViewportRect.xy) - 1);
            float4 tap = Reflections.Load(int3(q, 0));
            float4 other = Shading.Load(int3(q, 0));
            float dz = (tap.a - distance) / (.03 + .019 * distance);
            float agree = saturate(dot(urpLoadNormal(other.xy), n));
            float w = (x == 0 && y == 0) ? 1 : spread * pow(agree, 8) * exp2(-dz * dz - 12 * abs(other.z - roughness));
            // A luminance-weighted mean bounds the influence of isolated paths
            // to very bright emitters without clipping a coherent specular image.
            w /= 1 + spread * dot(tap.rgb, float3(.2126, .7152, .0722));
            sum += tap.rgb * w;
            weight += w;
        }
    }
    return sum / weight;
}

struct ResolveSettings {
    float ao;
    float bounce;
    uint packed;
    uint padding;
};
VK_PUSH_CONSTANT ConstantBuffer<ResolveSettings> Settings : register(b1);

[shader("vertex")]
ScreenPixel VSMain(uint vertex : SV_VertexID) {
    return screenVertex(vertex);
}

float3 urpIntegratedRadiance(int2 pixel, float3 p, float3 color, bool known) {
    float distance = length(p);
    if (distance >= 96 && !(ViewEffects & LC_SSR)) return color;
    float2 stamp = SurfaceDistance.Load(int3(pixel, 0));
    float4 surface = Shading.Load(int3(pixel, 0));
    float3 n = urpLoadNormal(surface.xy);
    UrpSurface material = urpSurfaceFromBuffer(BaseReflectance.Load(int3(pixel, 0)), surface.b, urpChannelsCode(stamp.y), urpFrostSheen(n.y, Wetness));
    float2 coord = urpHalfLightingIndex(pixel + .5, int2(ViewportRect.xy));
    float weight = 0;
    float3 incoming = 0, bent = 0;
    float ao = 0;
    if (Settings.ao > 0 || Settings.bounce > 0) {
        [unroll]
        for (int y = -1; y <= 1; ++y) {
            [unroll]
            for (int x = -1; x <= 1; ++x) {
                int2 q = pixel / 2 + int2(x, y);
                float2 d = coord - q;
                q = clamp(q, 0, (int2(ViewportRect.xy) - 1) / 2);
                float4 meta = Visibility.Load(int3(q, 0));
                float4 light = Irradiance.Load(int3(q, 0));
                float2 oct = float2(uint(light.w) & 31, uint(light.w) >> 5) / 31;
                float agreement = known ? saturate(dot(n, urpDecodeNormal(oct))) : 1;
                float dz = (meta.w - distance) / (.04 + .015 * distance);
                float w = pow(agreement, 8) * exp2(-dot(d, d) * .9 - min(32, dz * dz));
                incoming += light.rgb * w;
                bent += urpDecodeNormal(meta.xy) * w;
                ao += meta.z * w;
                weight += w;
            }
        }
    }
    bool substrate = urpReflects(material.roughness);
    bool glossy = known && (ViewEffects & LC_SSR) && (substrate || material.coat > 0);
    if (!glossy && (weight < .0001 || distance >= 96)) return color;
    UrpResponse response = (UrpResponse)0;
    if (known) response = urpResponse(material, saturate(dot(n, urpSafeUnit(-p))));
    if (glossy) {
        float width = substrate ? material.roughness : URP_COAT_WIDTH;
        float3 reflected = specularRadiance(pixel, distance, width, n);
        float visibility = weight > .0001 ? saturate(ao / weight) : 1;
        float3 fresnel = response.coat * lerp(1, visibility, URP_COAT_WIDTH);
        if (substrate) fresnel += response.base * lerp(1, visibility, material.roughness);
        color += reflected * fresnel * material.occlusion;
    }
    if (weight < .0001 || distance >= 96) return color;
    ao = saturate(ao / weight);
    float fade = 1 - smoothstep(48, 96, distance);
    if (!known) return color * (1 - saturate((1 - ao) * Settings.ao * fade));
    // The visible hemisphere only replaces the reflected diffuse term.
    // Opposite-side irradiance for a thin surface remains in the base pass.
    float3 diffuse = response.diffuse * (1 - material.transmission);
    float3 multibounce = urpDiffuseBounce(diffuse, ao);
    float3 sky = lerp(GroundBounce.rgb, AmbientSky.rgb, .54 + .46 * urpSafeUnit(bent).y);
    float3 ambient = lerp(GroundBounce.rgb, AmbientSky.rgb, .54 + .46 * n.y);
    float skyFactor = WorldEnvironment == LC_SURFACE ? surface.a * (.30 + .70 * surface.a) : 1;
    // Replace only the unavailable ambient hemisphere. An emissive texel retains its own radiance.
    float3 indirect = .83 * diffuse * material.occlusion * skyFactor * (sky * multibounce - ambient);
    float3 aoTerm = max(indirect, -.75 * color);
    color += aoTerm * saturate(Settings.ao * fade);
    color += diffuse * material.occlusion * (incoming / weight) * Settings.bounce * (1 - smoothstep(24, 48, distance));
    return max(0, color);
}

[shader("pixel")]
float4 PSMain(ScreenPixel input) : SV_Target0 {
    int2 pixel = int2(input.position.xy);
    float4 scene = SceneColor.Load(int3(pixel, 0));
    float depth = DepthPyramid.Load(int3(pixel, 0));
    if (depth == 0) return scene;
    float3 p = urpPosition(float3(input.position.xy, depth));
    bool terrain = Settings.packed && scene.a < 0;
    float3 color = urpIntegratedRadiance(pixel, p, scene.rgb, terrain);
    if (!terrain) return float4(color, scene.a);
    return float4(urpAerial(color, p, urpCoverage(-scene.a).x), 1);
}
