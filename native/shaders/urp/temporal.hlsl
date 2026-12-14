#include "urp/atmosphere.hlsli"
#include "screen.hlsli"

VK_BINDING(0, 2) Texture2D<float4> SceneColor : register(t0, space2);
VK_BINDING(1, 2) Texture2D<float> SceneDepth : register(t1, space2);
VK_BINDING(2, 2) Texture2D<float4> PreviousScene : register(t2, space2);

VK_BINDING(3, 2) Texture2D<float4> MotionVectors : register(t3, space2);
VK_BINDING(4, 2) Texture2D<float4> OpaqueBefore : register(t4, space2);

struct Parameters {
    float3 cameraMotion;
    uint reset;
};
VK_PUSH_CONSTANT ConstantBuffer<Parameters> Temporal : register(b1);

[shader("vertex")]
ScreenPixel VSMain(uint vertex : SV_VertexID) {
    return screenVertex(vertex);
}

#include "urp/temporal_filter.hlsli"

float3 decode(float3 c) {
    return max(0, float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z)) / max(.0001, 1 - c.x);
}

struct Resolved {
    float4 scene : SV_Target0;
    float4 history : SV_Target1;
#ifdef LC_UPSAMPLE
    float depth : SV_Depth;
#endif
};

[shader("pixel")]
Resolved PSMain(ScreenPixel input) {
    float2 outputPixel = input.position.xy;
    float2 sourceCenter = outputPixel * OutputRect.zw * ViewportRect.xy + JitterOffset;
    int2 last = int2(ViewportRect.xy) - 1;
    int2 xy = clamp(int2(floor(sourceCenter)), 0, last);
    float depth = SceneDepth.Load(int3(xy, 0));
    float4 source = SceneColor.Load(int3(xy, 0));
    float3 p = urpPosition(float3(sourceCenter, depth > 0 ? depth : .5));
    float4 motionSample = MotionVectors.Load(int3(xy, 0));
    float distance = depth > 0 ? min(1024, length(p)) : 2048;
    float3 center = urpEncodeTemporal(source.rgb);
    float3 lo = center, hi = center;
    float3 mean = 0, moment = 0;
    float3 filtered = 0;
    float total = 0, moments = 0;
    float nearest = depth, farthest = depth;
    int2 frontPixel = xy, backPixel = xy;
    float3 frontColor = center, backColor = center;
    float scale = ViewportRect.x * OutputRect.z;
    [unroll]
    for (int y = -1; y <= 1; ++y) {
        [unroll]
        for (int x = -1; x <= 1; ++x) {
            int2 pos = clamp(xy + int2(x, y), 0, last);
            float3 tap = x == 0 && y == 0 ? center : urpEncodeTemporal(SceneColor.Load(int3(pos, 0)).rgb);
            float neighborDepth = SceneDepth.Load(int3(pos, 0));
            if (neighborDepth > nearest) {
                frontPixel = pos;
                frontColor = tap;
            }
            if (neighborDepth < farthest) {
                backPixel = pos;
                backColor = tap;
            }
            nearest = max(nearest, neighborDepth);
            farthest = min(farthest, neighborDepth);
            float2 delta = pos + .5 - sourceCenter;
            float d2 = dot(delta, delta);
            float w = exp2(-d2 * (3.7 / max(.5, scale)));
            filtered += tap * w;
            total += w;
            float neighbor = exp2(-.58 * d2);
            mean += tap * neighbor;
            moment += tap * tap * neighbor;
            moments += neighbor;
            lo = min(lo, tap);
            hi = max(hi, tap);
        }
    }
    float3 current = filtered / total;
    mean /= moments;
    moment /= moments;
    float3 result = current;
    if (!Temporal.reset && motionSample.w < 1) {
        float4 motion = float4(motionSample.xy, motionSample.z, 0);
        float silhouette = smoothstep(.03, .12, (nearest - farthest) / max(.0000001, nearest));
        [branch]
        if (silhouette > 0) {
            float4 front = MotionVectors.Load(int3(frontPixel, 0));
            float4 back = MotionVectors.Load(int3(backPixel, 0));
            float position = (nearest - depth) / (nearest - farthest);
            motion = urpEdgeMotion(motionSample, front, back, position, silhouette);
        }
        float2 uv = outputPixel * OutputRect.zw + motion.xy;
        float travel = length(motion.xy * OutputRect.xy);
        float2 expected = float2(motionSample.z, motion.z);
        int2 previous = clamp(int2(uv * OutputRect.xy), 0, int2(OutputRect.xy) - 1);
        float4 prior = PreviousScene.Load(int3(previous, 0));
        float stationary = 1 - smoothstep(.045, 1.4, travel);
        float visible = urpSurfaceHistory(prior.a, expected, motion.w);
        float3 history = urpEncodeTemporal(prior.rgb);
        [branch]
        if (travel >= 1.0 / 256) {
            float4 footprint = urpTemporalFootprint(PreviousScene, uv * OutputRect.xy, int2(OutputRect.xy), expected, motion.w);
            history = footprint.rgb;
            visible = footprint.w;
        }
        if (any(uv <= 0) || any(uv >= 1)) visible = 0;
        float3 sigma = sqrt(max(0, moment - mean * mean));
        float moving = smoothstep(0, 14, travel);
        float3 extent = lerp(1.82, 1.09, moving) * sigma + float3(.002, .001, .001);
        float edge = smoothstep(.014, .096, hi.x - lo.x);
        float3 margin = stationary * (.006 + edge * .093 + motion.w * .052) * float3(1, .66, .66);
        lo = max(lo, mean - extent) - margin;
        hi = min(hi, mean + extent) + margin;
        float3 box = .5 * (lo + hi);
        float3 radius = max(.00001, (hi - lo) * .5);
        float3 delta = history - box;
        float3 units = abs(delta) / radius;
        float3 clipped = box + delta / max(1, max(units.x, max(units.y, units.z)));
        float overflow = length(history - clipped);
        float translucency = urpTranslucency(OpaqueBefore.Load(int3(xy, 0)).rgb, source.rgb);
        float reactive = max(motionSample.w, smoothstep(.012, .124, overflow));
        reactive = max(reactive, translucency * lerp(.22, .92, smoothstep(.007, .072, length(history - current))));
        // The colour of a partially covered edge lies on the segment
        // between its surface colours. Reject unrelated background detail
        // even if it has the same depth as the previous background.
        float3 axis = frontColor - backColor;
        float mix = saturate(dot(history - backColor, axis) / max(1e-7, dot(axis, axis)));
        float mismatch = length(history - lerp(backColor, frontColor, mix));
        reactive = max(reactive, motion.w * smoothstep(.012, .124, mismatch));
        float retention = lerp(.85, .62, moving * (1 - motion.w)) + .121 * stationary * edge;
        float2 gap = (xy + .5 - sourceCenter) / max(.5, scale);
        float support = exp2(-2 * dot(gap, gap));
        float weight = 1 - (1 - retention) * lerp(.36, 1.33, support);
        result = lerp(current, clipped, saturate(weight) * visible * (1 - reactive));
    }
    Resolved output;
    output.history = float4(decode(result), distance);
    output.scene = float4(output.history.rgb, source.a);
#ifdef LC_UPSAMPLE
    output.depth = depth;
#endif
    return output;
}
