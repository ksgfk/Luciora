#ifndef LUCIORA_URP_WAVES
#define LUCIORA_URP_WAVES
#include "urp/material.hlsli"

static const uint URP_STREAM = 1u << 24, URP_FALL = 2u << 24, URP_CONTAINED = 4u << 24;
static const uint URP_BASIN = 8u << 24, URP_LIFT = 16u << 24, URP_DRAG = 32u << 24, URP_IMPACT = 64u << 24;
static const float URP_TAU = 6.28318530718;

// A feature released at the lip travels d = v0*t + g*t*t/2. Use
// travel time as the texture coordinate, so phase and speed agree across
// block and section boundaries. The head at entry is one source depth.
float urpFallTime(float drop) {
    const float g = 9.81;
    const float v0 = sqrt(2 * g * (8.0 / 9));
    return 2 * drop / (sqrt(v0 * v0 + 2 * g * drop) + v0);
}

int urpCrest(uint fluid) {
    return (int(fluid) >> 28) * 256 + int((fluid >> 16) & 255);
}

float2 urpFlow(uint fluid) {
    return float2(int2(fluid.xx << uint2(24, 16)) >> 24) / 127;
}

// A drop has finite support in its own tile and vanishes before the phase wraps.
float2 urpRing(float2 position, float seed, float time) {
    float age = frac(time * 369 + seed);
    float2 v = frac(position) - .5 + .15 * (frac(seed * float2(37, 73)) - .5);
    float r = length(v);
    float d = r - .41 * age;
    float envelope = smoothstep(0, .055, age) * (1 - age) * (1 - smoothstep(.35, .42, r));
    return v / max(.01, r) * sin(d * 73) * exp2(-27 * abs(d)) * envelope;
}

struct UrpWave {
    float3 displacement;
    float2 gradient;
    float3 hessian;  // xx, xz, zz
    float2 curvature;  // sum of a^2 |k|^4 and a^2 |k|^6
    float wake;
    float rain;
};

// Integral wave numbers on a periodic world tile. Quantize the deep-water dispersion
// relation to complete cycles so that neither the time nor the origin wrap moves a crest.
void urpGerstner(inout UrpWave wave, float2 q, float2 cycles, float amplitude, float clock) {
    float2 k = cycles * (URP_TAU / 256);
    float magnitude = length(k);
    float rate = round(sqrt(9.81 * magnitude) * (204.8 / URP_TAU));
    float s, c;
    sincos(dot(k, q) - rate * clock, s, c);
    wave.displacement.y += amplitude * s;
    wave.displacement.xz += .56 * amplitude * c * k / magnitude;
    wave.gradient += amplitude * c * k;
    wave.hessian -= amplitude * s * k.xxy * k.xyy;
    float bending = amplitude * dot(k, k);
    wave.curvature += bending * bending * float2(1, dot(k, k));
}

#ifndef URP_LEGACY
#include "urp/wave_exposure.hlsli"
VK_BINDING(18, 0) Texture2D<float4> UrpWaveField : register(t18, space0);

void urpWake(inout UrpWave wave, float3 p, uint patchId, float2 texel) {
    float3 source = asfloat(Wakes[patchId].xyz);
    float2 q = (p.xz + CameraFraction.xz) - floor(CameraFraction.xz + source.xz);
    float edge = max(abs(q.x), abs(q.y));
    if (abs(p.y - source.y) > .65 || edge >= 11.8) return;
    float weight = (1 - smoothstep(10, 11.8, edge)) * (1 - smoothstep(.25, .65, abs(p.y - source.y)));
    float2 uv = (q * 8 + float2(96, 96 + patchId * 192)) * texel;
    float4 state = UrpWaveField.SampleLevel(LinearClampSampler, uv, 0);
    wave.displacement.y += weight * state.x;
    wave.wake += weight * state.z;
    float l = UrpWaveField.SampleLevel(LinearClampSampler, uv - float2(texel.x, 0), 0).x;
    float r = UrpWaveField.SampleLevel(LinearClampSampler, uv + float2(texel.x, 0), 0).x;
    float b = UrpWaveField.SampleLevel(LinearClampSampler, uv - float2(0, texel.y), 0).x;
    float t = UrpWaveField.SampleLevel(LinearClampSampler, uv + float2(0, texel.y), 0).x;
    wave.gradient += 4 * weight * float2(r - l, t - b);
    wave.hessian += weight * float3((r + l - 2 * state.x) * 64, state.w, (t + b - 2 * state.x) * 64);
}
#endif

#ifndef URP_LEGACY
void urpWaveForcing(inout UrpWave wave, UrpWaveExposure exposure, float storm) {
    float scale = .58 + storm * exposure.wind;
    float2 slope = storm * exposure.slope;
    float h = wave.displacement.y;
    float3 product = slope.xxy * wave.gradient.xyy + slope.xyy * wave.gradient.xxy;
    wave.hessian = wave.hessian * scale + product + (storm * h) * exposure.hessian;
    wave.gradient = wave.gradient * scale + slope * h;
    wave.displacement *= scale;
    wave.rain = exposure.rain;
}
#endif

UrpWave urpWaves(float3 relative, bool ripples) {
    float2 q = float2(CameraBlock.xz & 255) + CameraFraction.xz + relative.xz;
    float clock = frac(WorldSeconds * (5.0 / 1024)) * URP_TAU;
    float storm = .52 * Rainfall + .94 * Thunder;
    float scale = .58 + storm;
#ifndef URP_LEGACY
    if (storm > 0) scale = 1;
#endif
    UrpWave wave = (UrpWave)0;
    urpGerstner(wave, q, float2(21, 10), .028 * scale, clock);
    urpGerstner(wave, q, float2(34, -26), .016 * scale, clock);
    urpGerstner(wave, q, float2(-9, 67), .009 * scale, clock);
    if (ripples) {
        urpGerstner(wave, q, float2(117, 95), .007 * scale, clock);
        urpGerstner(wave, q, float2(-158, 206), .004 * scale, clock);
        urpGerstner(wave, q, float2(367, 123), .002 * scale, clock);
    }
#ifndef URP_LEGACY
    [branch]
    if (storm > 0) urpWaveForcing(wave, urpExposure(relative), storm);
    // Boat pressure and impacts also exist in a covered basin.
    if (ViewEffects & LC_INTERACTIVE_WATER) {
        uint width, height;
        UrpWaveField.GetDimensions(width, height);
        float2 texel = rcp(float2(width, height));
        [loop]
        for (uint i = 0; i < min(8u, WakeCount); ++i)
            urpWake(wave, relative, i, texel);
    }
#endif
    return wave;
}

float3 urpWaterVertex(float3 p, uint material, uint corner) {
    if ((material & 255) != URP_WATER || !(material & (1u << (18 + corner))) || dot(p, p) > 9216) return p;
    float fade = 1 - smoothstep(56, 96, length(p));
    return p + urpWaves(p, false).displacement * fade;
}

// d/dx or d/dz of the horizontal displacement per metre of depth.
// incident = eta * light + k * normal. Differentiating Snell's law
// gives dk = -k * eta / cosTransmitted * dot(light, dNormal).
float2 urpPortDerivative(float2 column, float3 normal, float3 light, float3 incident) {
    const float eta = 1.0 / 1.333;
    float3 tangent = -float3(column.x, 0, column.y);
    float3 dn = normal.y * (tangent - normal * dot(normal, tangent));
    float ct = max(1e-5, dot(incident, normal));
    float k = ct - eta * dot(light, normal);
    float3 change = k * (dn - normal * (eta / ct * dot(light, dn)));
    return (change.xz - incident.xz * (change.y / incident.y)) / incident.y;
}

// A surface point u illuminates u - depth * incident.xz/incident.y.
// Return the columns of its Jacobian, including the changing column
// height. The flat-surface limit is the identity at every sun elevation.
float4 urpPortJacobian(UrpWave wave, float depth, float3 normal, float3 light, float3 incident) {
    float2 s = incident.xz / incident.y;
    float2 dx = float2(1, 0) - s * wave.gradient.x - depth * urpPortDerivative(wave.hessian.xy, normal, light, incident);
    float2 dz = float2(0, 1) - s * wave.gradient.y - depth * urpPortDerivative(wave.hessian.yz, normal, light, incident);
    return float4(dx, dz);
}

// Pull the two rows of the horizontal projection back through Snell
// refraction, then project them onto the emitter's tangent plane. Their
// Gram matrix is the angular covariance in XZ for a unit input variance.
float3 urpProjectedDisk(float3 normal, float3 light, float3 incident) {
    const float eta = 1.0 / 1.333;
    float2 slope = incident.xz / incident.y;
    float3 dx = float3(1, -slope.x, 0);
    float3 dz = float3(0, -slope.y, 1);
    float ratio = eta * dot(normal, light) / max(1e-5, dot(normal, incident));
    dx += normal * ((ratio - 1) * dot(normal, dx));
    dz += normal * ((ratio - 1) * dot(normal, dz));
    dx -= light * dot(light, dx);
    dz -= light * dot(light, dz);
    return eta * eta * float3(dot(dx, dx), dot(dx, dz), dot(dz, dz));
}

// A uniform disc has variance R^2/4 per tangent axis. Convolution adds
// its projected covariance S to J J^T. Evaluate the determinant as a sum
// to avoid cancellation at line foci, and preserve gain one for flat water.
float urpFootprint(float4 j, float3 covariance) {
    float det = j.x * j.w - j.y * j.z;
    float detS = max(0, covariance.x * covariance.z - covariance.y * covariance.y);
    float2 x = j.xz;
    float2 z = j.yw;
    float mixed = dot(covariance, float3(dot(z, z), -2 * dot(x, z), dot(x, x)));
    float area2 = det * det + max(0, mixed) + detS;
    return sqrt((1 + covariance.x + covariance.z + detS) / max(1e-12, area2));
}
#endif
