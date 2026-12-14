#define URP_BUILD_CLUSTERS
#include "urp/clusters.hlsli"
VK_BINDING(0, 2) RWStructuredBuffer<uint> GridOutput : register(u0, space2);

void insertLight(uint cell, uint id) {
    uint first = urpCellStart(cell);
    uint word = id >> 5;
    InterlockedOr(GridOutput[first + (word >> 5)], 1u << (word & 31));
    InterlockedOr(GridOutput[first + urpLightPages() + word], 1u << (id & 31));
}

[shader("compute")]
// A light crossing the near plane can cover the entire grid. Its tiles
// share one workgroup, independently of any neighbouring small lights.
[numthreads(8, 8, 1)]
void CSMain(uint3 group : SV_GroupID, uint3 lane : SV_GroupThreadID) {
    uint id = group.x + group.y * 65535u;
    if (id >= LightCount) return;
    UrpLight source = UrpLights[id];
    float r = source.radius;
    float3 eye = mul((float3x3)ViewRotation, source.position);
    float z = -eye.z;
    float nearRadius = r + ((ViewEffects & LC_WATER_BED) ? 16 : 2);
    if (all(lane.xy == 0) && dot(eye, eye) <= nearRadius * nearRadius)
        insertLight(ClusterWidth * ClusterHeight * URP_CLUSTER_SLICES, id);
    if (z + r <= 0) return;

    // Project the sphere's bounding box including the jittered principal point.
    uint2 size = uint2(ClusterWidth, ClusterHeight);
    uint2 first = 0, last = size - 1;
    float2 scale = float2(Proj[0][0], Proj[1][1]);
    float4 clip = mul(Proj, float4(eye, 1));
    if (z > r) {
        float2 lo = clip.xy - (abs(scale) + abs(float2(Proj[0][2], Proj[1][2]))) * r;
        float2 hi = 2 * clip.xy - lo;
        lo = .5 + .5 * min(lo / (z - r), lo / (z + r));
        hi = .5 + .5 * max(hi / (z - r), hi / (z + r));
        if (any(hi < 0) || any(lo >= 1)) return;
        first = min(uint2(saturate(lo) * size), size - 1);
        last = min(uint2(saturate(hi) * size), size - 1);
    }
    uint nearSlice = urpClusterZ(z - r);
    uint farSlice = urpClusterZ(z + r);
    float2 shift = float2(Proj[0][2], Proj[1][2]);
    float2 unproject = rcp(max(1e-6, abs(scale)));
    float2 center = (clip.xy + shift * z) * unproject;
    // Pad for rounding at depth boundaries and off-centre projection.
    float padded = r + 4e-6 * max(1, abs(z) + r);
    [loop]
    for (uint y = first.y + lane.y; y <= last.y; y += 8) {
        [loop]
        for (uint x = first.x + lane.x; x <= last.x; x += 8) {
            float2 lower = 2.0 * uint2(x, y) / size - 1;
            float2 upper = lower + 2.0 / size;
            float2 lowerRadius = r * sqrt(scale * scale + (lower + shift) * (lower + shift));
            float2 upperRadius = r * sqrt(scale * scale + (upper + shift) * (upper + shift));
            if (any(lower * z - clip.xy > lowerRadius) || any(clip.xy - upper * z > upperRadius)) continue;
            // The infinite tile planes need not intersect the sphere at
            // the same depth. Bound the truncated pyramid in each slice
            // and reject only if its whole box misses the emitter.
            float2 a = (lower + shift) * unproject;
            float2 b = (upper + shift) * unproject;
            float front = max(0, z - r);
            [loop]
            for (uint slice = nearSlice; slice <= farSlice; ++slice) {
                float back = slice == farSlice ? z + r : exp2(.5 * slice - 1.5);
                float2 lo = min(a * front, a * back);
                float2 hi = max(b * front, b * back);
                float3 delta = max(0, float3(max(lo - center, center - hi), max(front - z, z - back)));
                if (dot(delta, delta) <= padded * padded)
                    insertLight(urpClusterCell(uint2(x, y), slice), id);
                front = back;
            }
        }
    }
}
