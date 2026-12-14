#include "urp/clouds.hlsli"
#include "screen.hlsli"

VK_BINDING(0, 2) Texture2D<float> SceneDepth : register(t0, space2);
VK_BINDING(1, 2) Texture2D<float4> PreviousClouds : register(t1, space2);

struct CloudHistory {
    float3 translation;
    uint reset;
};
VK_PUSH_CONSTANT ConstantBuffer<CloudHistory> History : register(b1);

[shader("vertex")]
ScreenPixel VSMain(uint vertex : SV_VertexID) {
    return screenVertex(vertex);
}

struct CloudResult {
    float4 radiance : SV_Target0;
    float2 support : SV_Target1;
};

[shader("pixel")]
CloudResult PSMain(ScreenPixel input) {
    CloudResult result = (CloudResult)0;
    if (WorldEnvironment != LC_SURFACE || WorldMedium != 0 || !(WorldFlags & LC_WORLD_CLOUDS)) return result;
    int2 origin = int2(input.position.xy) * 2;
    int2 last = int2(ViewportRect.xy) - 1;
    // Use the farthest visible ray of the footprint. The full-resolution
    // composite shortens the medium on the foreground side of a silhouette.
    float minimum = SceneDepth.Load(int3(origin, 0));
    minimum = min(minimum, SceneDepth.Load(int3(min(last, origin + int2(1, 0)), 0)));
    minimum = min(minimum, SceneDepth.Load(int3(min(last, origin + int2(0, 1)), 0)));
    minimum = min(minimum, SceneDepth.Load(int3(min(last, origin + 1), 0)));
    float3 p = urpPosition(float3(origin + 1, minimum > 0 ? minimum : .5));
    float3 ray = urpSafeUnit(p);
    float limit = minimum > 0 ? urpCloudLimit(length(p), urpSkyCoverage(p)) : URP_CLOUD_RANGE;
    float2 segment = urpCloudSegment(ray, limit);
    if (segment.y <= segment.x) {
        result.radiance.a = -1;
        return result;
    }
    float cloudDepth;
    float4 current = cloudLayer(ray, input.position.xy, FrameIndex, segment, cloudDepth);
    result.radiance = current;
    result.support = float2(min(URP_CLOUD_MARCH, segment.y - segment.x), cloudDepth);
    if (History.reset || cloudDepth <= 0) return result;
    float4 previous = mul(PrevViewProj, float4(ray * cloudDepth + History.translation, 1));
    float2 previousPixel = (.5 + .5 * previous.xy / max(.001, previous.w)) * ViewportRect.xy + PreviousJitter;
    float2 uv = previousPixel / (2 * ceil(.5 * ViewportRect.xy));
    if (previous.w <= 0 || any(uv <= 0) || any(uv >= 1)) return result;
    float4 history = PreviousClouds.SampleLevel(LinearClampSampler, uv, 0);
    if (history.a < 0 || any(history.rgb < 0)) return result;
    float delta = abs(current.a - history.a);
    result.radiance = lerp(current, history, .88 * (1 - smoothstep(.04, .35, delta)));
    return result;
}
