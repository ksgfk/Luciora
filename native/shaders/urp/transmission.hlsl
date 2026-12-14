#define URP_TRANSMISSION
#define STORAGE PACKED
#include "urp/caster.hlsli"
#include "urp/filter_depth.hlsli"

VK_BINDING(4, 0) Texture2D<float> UrpShadowMap : register(t4, space0);

// The transmission atlas has one texel per 2x2 directional depth samples.
// Reconstruct this pane's light-space plane at each sample before accumulating
// optical depth. Glass behind the first opaque surface cannot filter its light.
float visibleFraction(float4 position) {
    float dx = ddx_fine(position.z), dy = ddy_fine(position.z);
    if (!(ViewEffects & LC_DIRECTIONAL_SHADOWS)) return 1;
    int2 origin = int2(position.xy) * 2;
    float visibility = 0;
    [unroll]
    for (int i = 0; i < 4; ++i) {
        int2 offset = int2(i & 1, i >> 1);
        float depth = position.z + dot(float2(dx, dy), (float2(offset) - .5) * .5);
        float blocker = UrpShadowMap.Load(int3(origin + offset, 0));
        visibility += depth >= blocker ? .25 : 0;
    }
    return visibility;
}

[shader("pixel")]
OpticalMoments PSMain(Caster input) {
    float visibility = visibleFraction(input.position);
    if (visibility <= 0) discard;
    float4 pane = Atlas.SampleLevel(AtlasSampler, input.uv, 0);
    if (pane.a < .1) discard;
    float3 color = pane.rgb * input.tint;
    uint kind = input.material & 255;
    float distance = (input.position.z - .5) * 512;
    float3 transmittance;
    [branch]
    if (urpSlab(kind)) {
        transmittance = urpBoundary(input.material, float4(color, pane.a), input.incident).through;
        if (kind != URP_GLASS || !(input.material & 256)) {
            float width = urpShellWidth(input.material);
            float3 local = (input.local - .5) / width + .5;
            distance += width * urpChordOffset(saturate(local), KeyDirectionStars.xyz);
        }
    } else {
        float3 filterColor = max(.01, color / max(.01, max(color.r, max(color.g, color.b))));
        if (urpFoliage(kind)) {
            if (pane.a < .5) discard;
            transmittance = .07 + .38 * filterColor;
        } else if (kind == URP_WATER) {
            transmittance = lerp(1, filterColor, .16) * .97;
        } else {
            transmittance = (1 - .32 * pane.a) * lerp(1, filterColor, sqrt(pane.a));
        }
    }
    // Each visible boundary contributes half of the slab's optical depth.
    return urpFilterMoments(-.5 * visibility * log2(max(1e-5, transmittance)), distance);
}
