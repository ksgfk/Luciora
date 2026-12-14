#include <core/platform.hlsli>

VK_BINDING(0, 2) StructuredBuffer<uint> Histogram : register(t0, space2);
VK_BINDING(1, 2) Texture2D<float> LastExposure : register(t1, space2);
VK_BINDING(2, 2) RWTexture2D<float> CurrentExposure : register(u2, space2);
struct Parameters {
    float deltaSeconds;
    uint reset;
    float minEV;
    float maxEV;
};
VK_PUSH_CONSTANT ConstantBuffer<Parameters> Adapt : register(b0);
groupshared uint cdf[256];
groupshared float weighted[256];

[shader("compute")]
[numthreads(256, 1, 1)]
void CSMain(uint lane : SV_GroupIndex) {
    uint count = Histogram[lane];
    cdf[lane] = count;
    GroupMemoryBarrierWithGroupSync();
    for (uint offset = 1; offset < 256; offset <<= 1) {
        uint partial = lane >= offset ? cdf[lane - offset] : 0;
        GroupMemoryBarrierWithGroupSync();
        cdf[lane] += partial;
        GroupMemoryBarrierWithGroupSync();
    }
    // Meter log luminance between percentiles. Specular fireflies and
    // black letterboxes must not steer the whole view.
    float lo = cdf[255] * .08, hi = cdf[255] * .92;
    float population = max(0, min(hi, float(cdf[lane])) - max(lo, float(cdf[lane] - count)));
    float logY = (lane + .5) * (20.0 / 256) - 12;
    weighted[lane] = logY * population;
    GroupMemoryBarrierWithGroupSync();
    for (uint step = 128; step; step >>= 1) {
        if (lane < step) weighted[lane] += weighted[lane + step];
        GroupMemoryBarrierWithGroupSync();
    }
    if (!lane) {
        float mean = weighted[0] / max(.01, hi - lo);
        // Partial adaptation retains the difference between moonlit and sunlit scenes.
        float target = clamp(.6 * (log2(.22) - mean), Adapt.minEV, Adapt.maxEV);
        float previous = Adapt.reset ? target : LastExposure.Load(0);
        float seconds = target > previous ? 1.45 : .32;
        CurrentExposure[uint2(0, 0)] = lerp(previous, target, 1 - exp(-Adapt.deltaSeconds / seconds));
    }
}
