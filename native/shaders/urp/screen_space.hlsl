#include "urp/radiance.hlsli"
#include "screen.hlsli"

VK_BINDING(0, 2) Texture2D<float> DepthPyramid : register(t0, space2);
VK_BINDING(1, 2) Texture2D<float4> SceneColor : register(t1, space2);
VK_BINDING(2, 2) Texture2D<float4> Shading : register(t2, space2);
VK_BINDING(3, 2) Texture2D<float4> SurfaceDistance : register(t3, space2);
VK_BINDING(4, 2) Texture2D<float4> PreviousIrradiance : register(t4, space2);
VK_BINDING(5, 2) Texture2D<float4> PreviousVisibility : register(t5, space2);
VK_BINDING(6, 2) Texture2D<float4> PreviousRadiance : register(t6, space2);

struct LightingSettings {
    float3 translation;
    uint reset;
    float ao;
    float bounce;
    uint packed;
    uint resetRadiance;
};
VK_PUSH_CONSTANT ConstantBuffer<LightingSettings> Settings : register(b1);

[shader("vertex")]
ScreenPixel VSMain(uint vertex : SV_VertexID) {
    return screenVertex(vertex);
}

float3 positionAt(int2 xy) {
    xy = clamp(xy, 0, int2(ViewportRect.xy) - 1);
    return urpPosition(float3(xy + .5, DepthPyramid.Load(int3(xy, 0))));
}

float3 tangent(float3 a, float3 b, float3 p) {
    float3 u = p - a;
    float3 v = b - p;
    return dot(u, u) < dot(v, v) ? u : v;
}

// Integrate the unblocked cosine arc and its vector first moment in slice space.
float3 arcIntegral(float cosine, float angle) {
    float h = min(acos(clamp(cosine, -1, 1)), 1.57079633 + angle);
    float c = cos(h), s = sin(h), a = cos(angle), b = sin(angle);
    float area = .25 * (a - cos(2 * h - angle) + 2 * h * b);
    float radial = (a * (1 - c * c * c) + b * s * s * s) / 3;
    float side = (a * s * s * s + b * (2 - 3 * c + c * c * c)) / 3;
    return float3(area, radial, side);
}

float horizonVisibility(int2 pixel, float3 p, float3 n, float distance, float jitter, out float3 bent) {
    float3 v = -p / max(distance, .0001);
    const float radius = 1.6;
    float steps = clamp(.5 * radius * abs(Proj[1][1]) * ViewportRect.y / max(.1, distance), 4, 96);
    float2 axis = float2(cos(jitter * 1.04719755), sin(jitter * 1.04719755));
    float visible = 0;
    float3 moment = 0;
    [loop]
    for (int i = 0; i < 3; ++i) {
        float3 side = urpPosition(float3(pixel + .5 + axis, DepthPyramid.Load(int3(pixel, 0)))) - p;
        side = urpSafeUnit(side - v * dot(side, v));
        float2 projected = float2(max(1e-5, dot(n, v)), dot(n, side));
        float angle = atan2(projected.y, projected.x);
        [unroll]
        for (int signIndex = 0; signIndex < 2; ++signIndex) {
            float sideSign = signIndex == 0 ? 1 : -1;
            float horizon = -1;
            [unroll]
            for (int j = 0; j < 5; ++j) {
                float f = (j + .35 + .65 * jitter) / 5;
                float offset = 1 + f * f * steps;
                float2 uv = (pixel + .5 + axis * (sideSign * offset)) * ViewportRect.zw;
                if (any(uv <= 0) || any(uv >= 1)) continue;
                int level = max(0, int(floor(log2(offset))) - 2);
                int2 size = max(1, int2(ViewportRect.xy) >> level);
                int2 cell = int2(uv * size);
                float z = DepthPyramid.Load(int3(cell, level));
                float3 d = urpPosition(float3((cell + .5) / size * ViewportRect.xy, z)) - p;
                float r2 = max(dot(d, d), 1e-7);
                float inv = rsqrt(r2);
                float falloff = saturate(1 - r2 / (radius * radius));
                float cosine = (dot(v, d) - .012) * inv;
                horizon = max(horizon, lerp(-1, cosine, falloff));
            }
            float3 integral = length(projected) * arcIntegral(horizon, angle * sideSign);
            visible += integral.x;
            moment += integral.y * v + integral.z * sideSign * side;
        }
        axis = float2(.5 * axis.x - .8660254 * axis.y, .8660254 * axis.x + .5 * axis.y);
    }
    bent = urpSafeUnit(moment + .0001 * n);
    return saturate(visible / 3);
}

float3 diffuseRay(float3 p, float3 n, float sky, float2 random) {
    float3 direction = mul(float3(urpDisk(random), sqrt(1 - random.y)), urpTangentSpace(n));
    float2 hit;
    float offset = max(.015, length(p) * ViewportRect.w);
    if (!urpTrace(DepthPyramid, p + n * offset, 7 * direction, max(.12, offset * 3), 32, hit)) return 0;
    int2 pixel = int2(hit * ViewportRect.xy);
    float3 q = positionAt(pixel);
    float3 path = q - p;
    float r2 = dot(path, path);
    float4 stamp = SurfaceDistance.Load(int3(pixel, 0));
    if (dot(path, n) < offset || r2 > 49 || !urpHasSurface(stamp.x, length(q))) return 0;
    float4 source = Shading.Load(int3(pixel, 0));
    float3 emitter = urpLoadNormal(source.xy);
    if (dot(emitter, path) >= 0) return 0;
    float4 emission = SceneColor.Load(int3(pixel, 0));
    if (emission.a >= 0) return 0;
    float3 radiance = max(0, emission.rgb);
    if (!Settings.resetRadiance) radiance = urpPreviousRadiance(PreviousRadiance, q + Settings.translation + urpDeformation(stamp), radiance);
    float gate = WorldEnvironment == LC_SURFACE ? 1 - smoothstep(.08, .5, source.a - sky) : 1;
    float fade = 1 - smoothstep(16, 49, r2);
    // This is a distinct segment from either surface to the eye.
    // Check intervening voxels, including geometry missing from Hi-Z.
    float3 through = urpLightPath(p + .005 * n, q + .005 * emitter, true);
    return radiance * through * (gate * fade);
}

struct Indirect {
    float4 irradiance : SV_Target0;
    float4 visibility : SV_Target1;
};

[shader("pixel")]
Indirect PSMain(ScreenPixel input) {
    int2 pixel = min(int2(ViewportRect.xy) - 1, int2(input.position.xy) * 2 + 1);
    float3 p = positionAt(pixel);
    float distance = length(p);
    Indirect result = (Indirect)0;
    if (distance > 96) return result;
    float4 stamp = SurfaceDistance.Load(int3(pixel, 0));
    bool known = Settings.packed && SceneColor.Load(int3(pixel, 0)).a < 0;
    float4 surface = Shading.Load(int3(pixel, 0));
    float3 n = urpLoadNormal(surface.xy);
    if (!known) {
        float3 tx = tangent(positionAt(pixel - int2(1, 0)), positionAt(pixel + int2(1, 0)), p);
        float3 ty = tangent(positionAt(pixel - int2(0, 1)), positionAt(pixel + int2(0, 1)), p);
        n = urpSafeUnit(cross(tx, ty));
        if (dot(n, p) > 0) n = -n;
    }
    uint2 tile = uint2(input.position.xy);
    float jitter = urpBlueNoise(tile, FrameIndex);
    float3 bent = n;
    float ao = 1;
    if (Settings.ao > 0) ao = horizonVisibility(pixel, p, n, distance, jitter, bent);
    float3 bounce = 0;
    if (known && Settings.bounce > 0 && distance < 48 && WorldMedium != 2) {
        float radius = urpBlueNoise(tile.yx + uint2(5, 7), FrameIndex * 3);
        float2 random = float2(jitter, radius);
        bounce = .5 * (diffuseRay(p, n, surface.a, random) + diffuseRay(p, n, surface.a, frac(random + float2(.5, .5))));
    }
    bool valid;
    float3 previous = p + Settings.translation;
    if (known) previous += urpDeformation(stamp);
    float2 uv = urpPreviousUv(previous, valid);
    if (!Settings.reset && valid) {
        int2 size = int2(ViewportRect.xy);
        float2 sampleIndex = urpHalfLightingIndex(uv * size, size);
        float3 oldBent = 0, oldBounce = 0;
        float oldAo = 0, total = 0;
        float range = length(previous);
        [unroll]
        for (int i = 0; i < 4; ++i) {
            int2 corner = int2(i & 1, i >> 1);
            int3 oldPixel = int3(min(int2(sampleIndex) + corner, (size - 1) / 2), 0);
            float4 surfaceAtTap = PreviousVisibility.Load(oldPixel);
            float4 history = PreviousIrradiance.Load(oldPixel);
            float2 oct = float2(uint(history.w) & 31, uint(history.w) >> 5) / 31;
            float error = abs(range - surfaceAtTap.w);
            float weight = urpTent(frac(sampleIndex), corner) * smoothstep(.75, .98, dot(n, urpDecodeNormal(oct)));
            weight *= 1 - smoothstep(.02, .065 + .025 * distance, error);
            total += weight;
            oldAo += weight * surfaceAtTap.z;
            oldBent += weight * urpDecodeNormal(surfaceAtTap.xy);
            oldBounce += weight * history.rgb;
        }
        const float blend = .91;
        float keep = 1 - total * blend;
        ao = ao * keep + oldAo * blend;
        bent = urpSafeUnit(bent * keep + oldBent * blend);
        bounce = bounce * keep + oldBounce * blend;
    }
    uint2 oct = uint2(round(urpEncodeNormal(n) * 31));
    result.irradiance = float4(bounce, float(oct.x + oct.y * 32));
    result.visibility = float4(urpEncodeNormal(bent), ao, distance);
    return result;
}
