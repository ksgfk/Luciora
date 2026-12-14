#include "common/lc_target.hlsli"
#include "urp/atmosphere.hlsli"
#include "urp/clusters.hlsli"

VK_BINDING(0, 2) Texture2D<float> SceneDepth : register(t0, space2);

struct Plume {
    float4 position : SV_Position;
    VK_LOCATION(0) nointerpolation float4 center : TEXCOORD0;
    VK_LOCATION(1) nointerpolation float strength : TEXCOORD1;
};

[shader("vertex")]
Plume VSMain(uint vertex : SV_VertexID, uint instance : SV_InstanceID) {
    const float2 corners[] = {float2(-1, -1), float2(1, -1), float2(-1, 1),
                              float2(-1, 1), float2(1, -1), float2(1, 1)};
    UrpLight source = UrpLights[instance];
    Plume output = (Plume)0;
    output.position = float4(2, 2, 0, 1);
    float distance = length(source.position);
    if (!(source.flags & 8) || distance > 32) return output;
    // The radiance of an emitting lava patch is proportional to its area.
    float radius = clamp(.38 * sqrt(source.intensity / 5), .38, 2.2);
    float3 center = source.position + float3(0, .58, 0);
    uint disk = (source.flags >> 7) & 7;
    if (disk) {
        float3 normal = urpDiskNormal(disk - 1);
        // Keep the plume on the air side of a sheet of falling lava.
        if (dot(source.position, normal) >= 0) return output;
        center += .5 * (normal - float3(0, 1, 0));
    }
    float4 clip = mul(ViewProj, float4(center, 1));
    float extent = max(1.55, radius * 2.6);
    if (clip.w < -extent) return output;
    float2 uv = clip.w <= extent ? 0 : clip.xy / clip.w;
    float2 halfSize = clip.w <= extent ? 1 : abs(float2(Proj[0][0], Proj[1][1])) * extent / (clip.w - extent);
    output.position = lcTargetClip(float4(clamp(uv + halfSize * corners[vertex], -1, 1), .5, 1));
    output.center = float4(center, radius);
    output.strength = 1 - smoothstep(16, 32, distance);
    return output;
}

// Integrate a world-space ellipsoidal hot-air plume along the eye ray. Stop at
// the opaque receiver, so an emitter behind a wall cannot distort the wall.
[shader("pixel")]
float2 PSMain(Plume input) : SV_Target0 {
    float2 uv = input.position.xy / ceil(ViewportRect.xy / 2);
    int2 pixel = int2(uv * ViewportRect.xy);
    float depth = SceneDepth.Load(int3(pixel, 0));
    float3 ray = urpSafeUnit(urpPosition(float3(uv * ViewportRect.xy, .5)));
    float limit = depth > 0 ? length(urpPosition(float3(uv * ViewportRect.xy, depth))) : 64;
    float3 radius = float3(input.center.w, .59, input.center.w);
    float3 v = ray / radius, q = input.center.xyz / radius;
    float inv = rcp(dot(v, v));
    float t = dot(q, v) * inv;
    float sigma = sqrt(inv);
    if (t < -sigma || t > limit + sigma) return 0;
    float3 r = v * t - q;
    float density = exp(-.5 * dot(r, r)) * smoothstep(-sigma, sigma, limit - t);
    float3 p = ray * max(0, t);
    float2 xz = urpWorldXZ(p);
    float y = p.y + CameraFraction.y + CameraBlock.y;
    float2 column = xz * 2 + float2(.5, 1) * (y * 3 - 256 * frac(WorldSeconds * (15.0 / 1024)));
    float2 curl = float2(urpNoise(column), urpNoise(column + 32.2)) - .5;
    return curl * density * input.strength;
}
