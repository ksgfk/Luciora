#include <core/platform.hlsli>
#define URP_BAKE_ENERGY
#include "urp/energy.hlsli"

VK_BINDING(0, 2) VK_IMAGE_FORMAT("rgba16f") RWTexture2D<float4> Result : register(u0, space2);

groupshared float Coat[64];
groupshared float4 Integrals[64];
groupshared float2 Second[64];

// A stretched view defines a uniform spherical cap of directions whose halfway
// vectors sample visible GGX normals. G2 / G1 is then the remaining path weight.
float4 singleScatter(float nv, float alpha, bool weighted) {
    float3 v = float3(sqrt(saturate(1 - nv * nv)), 0, nv);
    float3 stretched = normalize(float3(v.xy * alpha, nv));
    float sv = length(float2(v.x * alpha, nv));
    float4 sum = 0;
    const uint samples = 2048;
    [loop]
    for (uint i = 0; i < samples; ++i) {
        float z = 1 - (1 + stretched.z) * ((i + .5) / samples);
        float2 circle;
        sincos(reversebits(i) * (6.28318530718 / 4294967296.0), circle.x, circle.y);
        float3 h = normalize((stretched + float3(circle * sqrt(saturate(1 - z * z)), z)) * float3(alpha, alpha, 1));
        float vh = saturate(dot(v, h));
        float nl = saturate(2 * vh * h.z - nv);
        float sl = sqrt(lerp(alpha * alpha, 1, nl * nl));
        float weight = nl * (nv + sv) / (nl * sv + nv * sl);
        float f = 1 - vh;
        float2 kernel = weight * float2(1, f * f * f * f * f);
        sum.xy += kernel;
        if (weighted) {
            float x = nl * 63;
            uint j = min(62u, uint(x));
            sum.zw += lerp(Coat[j], Coat[j + 1], x - j) * kernel;
        }
    }
    return sum / samples;
}

// Stratified in cosine and low-discrepancy in azimuth. Opposite
// azimuths have identical weights, so only half the circle is needed.
float2 fibres(float nv, float roughness) {
    float2 sum = 0;
    const uint samples = 2048;
    [loop]
    for (uint i = 0; i < samples; ++i) {
        float nl = (i + .5) / samples;
        float x = nl * 63;
        uint j = min(62u, uint(x));
        float c = lerp(Coat[j], Coat[j + 1], x - j);
        float cosine = cos(reversebits(i) * (3.14159265 / 4294967296.0));
        float vl = nl * nv + cosine * sqrt((1 - nl * nl) * (1 - nv * nv));
        float nh2 = (nl + nv) * (nl + nv) / max(1e-8, 2 + 2 * vl);
        sum += float2(1, c) * (nl * urpCharlie(nv, nl, nh2, roughness));
    }
    return sum * (2.0 / samples);
}

// All 64 lanes stay in one group. A group first computes the fixed
// film response C(mu), then integrates B, B[C] and <C, B[C]> for one row
// of substrate roughness. No readback or cross-group ordering is needed.
[shader("compute")]
[numthreads(64, 1, 1)]
void CSMain(uint3 thread : SV_DispatchThreadID) {
    uint i = thread.x;
    float nv = saturate(i / 63.0);
    float cosine = (i == 63 ? nv : 2 * nv) / 63;
    float2 film = singleScatter(max(.0001, nv), URP_COAT_WIDTH * URP_COAT_WIDTH, false).xy;
    Integrals[i] = float4(film * cosine, 0, 0);
    GroupMemoryBarrierWithGroupSync();
    [unroll]
    for (uint span = 32; span; span >>= 1) {
        if (i < span) Integrals[i] += Integrals[i + span];
        GroupMemoryBarrierWithGroupSync();
    }
    float2 average = Integrals[0].xy;
    float c = urpEnvironmentResponse(URP_COAT_F0, float4(film, average)).x;
    Coat[i] = c;
    GroupMemoryBarrierWithGroupSync();
    float r = saturate(thread.y / 63.0);
    float4 e = singleScatter(max(.0001, nv), max(.0001, r * r), true);
    Integrals[i] = e * cosine;
    Second[i] = e.zw * (c * cosine);
    GroupMemoryBarrierWithGroupSync();
    [unroll]
    for (uint stride = 32; stride; stride >>= 1) {
        if (i < stride) {
            Integrals[i] += Integrals[i + stride];
            Second[i] += Second[i + stride];
        }
        GroupMemoryBarrierWithGroupSync();
    }
    Result[thread.xy] = float4(e.xy, Integrals[0].xy);
    Result[thread.xy + uint2(64, 0)] = float4(e.zw, Integrals[0].zw);
    if (!i) {
        float mean = urpEnvironmentResponse(URP_COAT_F0, average.xyxy).x;
        float missed = saturate((mean - Integrals[0].z) / max(.0001, 1 - Integrals[0].x));
        Result[uint2(128, thread.y)] = float4(Second[0], mean, missed);
    }

    // Charlie with approximate visibility can exceed unit reflectance
    // at grazing angles. One scale for the entire row preserves reciprocity.
    float2 fabric = fibres(nv, r);
    GroupMemoryBarrierWithGroupSync();
    Integrals[i] = float4(fabric * cosine, fabric.y * c * cosine, fabric.x);
    GroupMemoryBarrierWithGroupSync();
    [unroll]
    for (uint step = 32; step; step >>= 1) {
        if (i < step) {
            Integrals[i].xyz += Integrals[i + step].xyz;
            Integrals[i].w = max(Integrals[i].w, Integrals[i + step].w);
        }
        GroupMemoryBarrierWithGroupSync();
    }
    float scale = rcp(max(1, Integrals[0].w));
    float3 means = Integrals[0].xyz * scale;
    Result[thread.xy + uint2(129, 0)] = float4(fabric * scale, means.x, scale);
    if (!i) {
        float mean = urpEnvironmentResponse(URP_COAT_F0, average.xyxy).x;
        float escape = saturate((mean - means.y) / (1 - means.x));
        Result[uint2(193, thread.y)] = float4(means.yz, mean, escape);
    }
}
