#ifndef LUCIORA_URP_FOLIAGE_MOTION
#define LUCIORA_URP_FOLIAGE_MOTION

// Two finite, normal binary16 words carry 11:8:11 bits of signed displacement.
// Square-root companding retains submillimetre motion near rest. The depth
// clear value and all rigid surfaces reserve (0,0), independent of handedness.
static const float3 LC_BEND_RANGE = float3(1, .125, 1);
static const float3 LC_BEND_SCALE = float3(1023, 127, 1023);

float2 urpPackBend(float3 delta) {
    if (!any(delta)) return 0;
    float3 curve = sign(delta) * sqrt(saturate(abs(delta) / LC_BEND_RANGE));
    uint3 code = uint3(round(curve * LC_BEND_SCALE) + LC_BEND_SCALE);
    uint2 words = code.xz | (((code.yy >> uint2(0, 4)) & 15) << 11);
    return f16tof32(((words & 0x3fffu) + 0x400u) | ((words & 0x4000u) << 1));
}

float3 urpUnpackBend(float2 encoded) {
    uint2 bits = f32tof16(encoded);
    uint2 words = ((bits & 0x7fffu) - 0x400u) | ((bits >> 1) & 0x4000u);
    uint y = (words.x >> 11) | ((words.y >> 11) << 4);
    float3 curve = (float3(words.x & 0x7ffu, y, words.y & 0x7ffu) - LC_BEND_SCALE) / LC_BEND_SCALE;
    return curve * abs(curve) * LC_BEND_RANGE;
}

float3 urpDeformation(float4 stamp) {
    if ((ViewEffects & LC_WIND_MOTION) && stamp.z != 0) return urpUnpackBend(stamp.zw);
    return 0;
}
#endif
