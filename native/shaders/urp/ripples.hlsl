#include <core/platform.hlsli>

// One 24-block surface per source. The y axis concatenates independent patches.
// Each 8x8 thread group covers a block from the client's free-surface mask.
VK_BINDING(0, 2) StructuredBuffer<uint> Patches : register(t0, space2);
VK_BINDING(1, 2) Texture2D<float4> Previous : register(t1, space2);
VK_BINDING(2, 2) VK_IMAGE_FORMAT("rgba16f") RWTexture2D<float4> Result : register(u2, space2);

struct Integration {
    float dt, remaining;
    uint first, pad;
};
VK_PUSH_CONSTANT ConstantBuffer<Integration> Step : register(b0);

bool wet(uint address, int2 cell) {
    if (any(uint2(cell) >= 192)) return false;
    return (Patches[address + 4 + (cell.y >> 3)] >> (cell.x >> 3)) & 1;
}

float4 state(int2 cell, int3 mapping) {
    int2 tile = cell + mapping.xy;
    if (mapping.z < 0 || any(uint2(tile) >= 192)) return 0;
    return Previous.Load(int3(tile + int2(0, mapping.z * 192), 0));
}

float2 neighbor(uint address, int2 cell, int3 mapping, float2 center) {
    // No normal flux through a dry wall. A newly flooded cell has zero state.
    if (!wet(address, cell)) return center;
    return state(cell, mapping).rg;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    uint address = id.z * 28;
    int2 cell = int2(id.xy);
    uint2 outCell = id.xy + uint2(0, 192 * id.z);
    if (!wet(address, cell)) {
        Result[outCell] = 0;
        return;
    }
    uint key = Patches[address + 3];
    int3 mapping = Step.first ? int3((int2(key.xx << uint2(24, 16)) >> 24) * 8, int(key >> 16) - 1)
                              : int3(0, 0, int(id.z));
    float4 last = state(cell, mapping);
    float2 center = last.xy;
    float2 a = neighbor(address, cell + int2(-1, 0), mapping, center);
    float2 b = neighbor(address, cell + int2( 1, 0), mapping, center);
    float2 c = neighbor(address, cell + int2(0, -1), mapping, center);
    float2 d = neighbor(address, cell + int2(0,  1), mapping, center);
    float2 laplacian = (a + b + c + d - 4 * center) * 64;
    uint motion = Patches[address + 2];
    float pressure = 0, entrainment = 0;
    if (motion != 0) {
        float2 velocity = float2(int2(motion.xx << uint2(24, 16)) >> 24) * (12.0 / 127);
        float diameter = max(.45, ((motion >> 16) & 255) * (4.0 / 255));
        float impulse = (motion >> 24) / 255.0;
        float2 offset = (cell + .5) * .125 - asfloat(uint2(Patches[address], Patches[address + 1])) + Step.remaining * velocity;
        // The pressure Laplacian of a moving Gaussian has a depression and a
        // compensating rim. Integrating it over the plane adds no water.
        float variance = diameter * diameter / 16;
        float radius = .5 * dot(offset, offset) / variance;
        // Convert stagnation pressure to equivalent head. Cap it at the
        // immersed draft of a displacement hull instead of scaling indefinitely.
        float speed = length(velocity);
        float head = min(.18 * diameter, .5 * speed * speed / 9.81);
        float profile = exp(-radius);
        pressure = (radius - 1) * profile * (head + impulse * .23) * (2 * 9.81 * .42 / variance);
        // Air entrainment is highest on the rim of a fast moving hull.
        float froude = speed * rsqrt(9.81 * diameter);
        float shearRate = speed / diameter * smoothstep(.3, .95, froude);
        entrainment = (2 * shearRate * radius + 12 * impulse) * profile;
    }
    // Linear gravity waves on the upper 42 cm of the column, semi-implicit
    // Euler in velocity. c * dt / dx <= sqrt(g*.42)*8/30 < 1/sqrt(2).
    float acceleration = 9.81 * .42 * laplacian.x + .008 * laplacian.y + pressure;
    float edge = min(min(cell.x, cell.y), min(191 - cell.x, 191 - cell.y)) * .125;
    float sponge = 1 - smoothstep(0, 2, edge);
    float damping = exp(-Step.dt * (1.9 + 12 * sponge));
    float velocity = (center.y + Step.dt * acceleration) * damping;
    float elevation = (center.x + Step.dt * velocity) * exp(-Step.dt * 6 * sponge);
    // A crest in downward free fall begins to break. Surviving bubbles
    // occupy a fraction of the surface and decay independently of the wave.
    float breaking = max(0, -acceleration / 9.81 - 1);
    float remaining = last.z * exp(-Step.dt * (1.5 + 6 * sponge));
    float bubbles = 1 - (1 - remaining) * exp(-Step.dt * (entrainment + breaking));
    float crossed = neighbor(address, cell + int2(1, 1), mapping, center).x;
    float mixed = (crossed + center.x - b.x - d.x) * 64;
    Result[outCell] = float4(elevation, velocity, bubbles, mixed);
}
