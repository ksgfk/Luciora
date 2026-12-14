#include "urp/reflection.hlsli"
#include "screen.hlsli"

VK_BINDING(0, 2) Texture2D<float4> SceneColor : register(t0, space2);
VK_BINDING(1, 2) Texture2D<float4> Shading : register(t1, space2);
VK_BINDING(2, 2) Texture2D<float4> SurfaceDistance : register(t2, space2);
VK_BINDING(3, 2) Texture2D<float4> PreviousReflection : register(t3, space2);

VK_BINDING(4, 2) Texture2D<float4> BaseReflectance : register(t4, space2);

struct ReflectionHistory {
    float3 translation;
    uint reset;
};
VK_PUSH_CONSTANT ConstantBuffer<ReflectionHistory> History : register(b1);

[shader("vertex")]
ScreenPixel VSMain(uint vertex : SV_VertexID) {
    return screenVertex(vertex);
}

float3 lobe(float3 p, float3 n, float3 v, float distance, float roughness, float sky, float2 random) {
    // Only the screen ray is stochastic. Convolving the probe about that
    // ray would apply the GGX filter twice.
    float3 color = urpProbe(reflect(-v, n), roughness, sky);
    if (distance < 72) {
        float3 ray = urpGlossyRay(n, v, roughness, random);
        float3 origin = p + n * max(.02, distance * ViewportRect.w);
        float3 traced = urpReflectedRadiance(SceneColor, origin, ray, roughness, color);
        color = lerp(traced, color, smoothstep(48, 72, distance));
    }
    return color;
}

[shader("pixel")]
float4 PSMain(ScreenPixel input) : SV_Target0 {
    int3 pixel = int3(input.position.xy, 0);
    float4 stamp = SurfaceDistance.Load(pixel);
    float distance = stamp.x;
    float4 attributes = Shading.Load(pixel);
    float roughness = attributes.b;
    if (distance <= 0) return 0;
    float3 n = urpLoadNormal(attributes.xy);
    UrpSurface material = urpSurfaceFromBuffer(BaseReflectance.Load(pixel), roughness, urpChannelsCode(stamp.y), urpFrostSheen(n.y, Wetness));
    bool substrate = urpReflects(roughness);
    if (!substrate && material.coat <= 0) return 0;
    float3 p = urpPosition(float3(input.position.xy, UrpDepthPyramid.Load(pixel)));
    if (SceneColor.Load(pixel).a >= 0) return 0;
    float3 v = urpSafeUnit(-p);
    float2 random = float2(urpBlueNoise(pixel.xy, FrameIndex), urpBlueNoise(pixel.yx + 5u, FrameIndex * 3));
    float3 color = lobe(p, n, v, distance, substrate ? roughness : URP_COAT_WIDTH, attributes.w, random);
    [branch]
    if (material.coat > 0 && substrate && abs(roughness - URP_COAT_WIDTH) > 1.0 / 255) {
        // Preserve incoming radiance in the history. Resolve the two
        // microfacet distributions with independent projected footprints.
        UrpResponse response = urpResponse(material, saturate(dot(n, v)));
        float3 film = lobe(p, n, v, distance, URP_COAT_WIDTH, attributes.w, 1 - random);
        color = lerp(color, film, response.coat / max(1e-5, response.base + response.coat));
    }
    if (!substrate) roughness = URP_COAT_WIDTH;
    bool valid;
    float3 previous = p + History.translation + urpDeformation(stamp);
    float2 uv = urpPreviousUv(previous, valid);
    if (valid && !History.reset) {
        float2 pixelAtHit = uv * ViewportRect.xy;
        float4 history = urpHistoryRadiance(PreviousReflection, pixelAtHit, int2(ViewportRect.xy), length(previous), .03 + .014 * distance);
        float movement = length((pixelAtHit - PreviousJitter) - (input.position.xy - JitterOffset));
        float weight = lerp(.92, .52, smoothstep(1, 16, movement));
        float tolerance = .12 + 3 * roughness;
        float3 clipped = clamp(history.rgb / max(.00001, history.a), max(0, color - tolerance), color + tolerance);
        color = lerp(color, clipped, history.a * weight);
    }
    return float4(color, distance);
}
