#ifndef LUCIORA_URP_WAVE_EXPOSURE
#define LUCIORA_URP_WAVE_EXPOSURE
#include "urp/world_volume.hlsli"

// Value and horizontal derivatives of the weather forcing. The height,
// surface normal and caustic Jacobian must describe the same wave.
struct UrpWaveExposure {
    float wind;
    float2 slope;
    float3 hessian;
    float rain;
};

float2 urpExposedColumn(uint3 cell) {
    uint base = urpWaterSlot(cell);
    if (!base) return 0;
    uint column = (cell.x & 15) + 16 * (cell.z & 15);
    uint code = UrpWorldVolume[base + 576 + (column >> 2)] >> ((column & 3) * 8);
    if ((code & 31) != (cell.y & 15) + 1) return 0;
    return float2(1, (code >> 5) & 1);
}

// Interpolate at cell centres using a quintic with vanishing first and
// second derivatives at both endpoints. A roof cuts off the wind without
// introducing a crease or a line of divergent caustics at its edge.
UrpWaveExposure urpWaveWindow(float2 t, float4 corners) {
    float2 f = t * t * t * (10 + t * (-15 + t * 6));
    float2 v = t * (1 - t);
    float2 df = 30 * v * v;
    float2 ddf = 60 * v * (1 - 2 * t);
    float2 x = corners.yw - corners.xz;
    float2 z = corners.zw - corners.xy;
    float2 gradient = float2(lerp(x.x, x.y, f.y), lerp(z.x, z.y, f.x));
    UrpWaveExposure result;
    result.wind = lerp(lerp(corners.x, corners.y, f.x), lerp(corners.z, corners.w, f.x), f.y);
    result.slope = df * gradient;
    result.hessian = float3(ddf.x * gradient.x, df.x * df.y * (x.y - x.x), ddf.y * gradient.y);
    result.rain = 0;
    return result;
}

UrpWaveExposure urpExposure(float3 p) {
    UrpWaveExposure result = (UrpWaveExposure)0;
    result.wind = result.rain = 1;
    float edge = max(abs(p.x), max(abs(p.y), abs(p.z)));
    [branch]
    if (edge < 47 && (ViewEffects & LC_WATER_COLUMNS)) {
        float3 q = urpGridPoint(p);
        // Half a level accounts for a crest slightly above a block
        // boundary without selecting the block below the shallowest flow.
        uint3 cell = uint3(floor(q - float3(.5, 1.0 / 18, .5)));
        float2 t = frac(q.xz - .5);
        float2 a = urpExposedColumn(cell);
        float2 b = urpExposedColumn(cell + uint3(1, 0, 0));
        float2 c = urpExposedColumn(cell + uint3(0, 0, 1));
        float2 d = urpExposedColumn(cell + uint3(1, 0, 1));
        result = urpWaveWindow(t, float4(a.x, b.x, c.x, d.x));
        float rain = t.y < .5 ? (t.x < .5 ? a.y : b.y) : (t.x < .5 ? c.y : d.y);
        float weight = 1 - smoothstep(40, 47, edge);
        result.rain = lerp(1, rain, weight);
        result.wind = lerp(1, result.wind, weight);
        result.slope *= weight;
        result.hessian *= weight;
    }
    return result;
}
#endif
