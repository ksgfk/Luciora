#include "urp/deferred.hlsli"
#include "urp/foliage_motion.hlsli"

VK_BINDING(0, 2) Texture2D<float4> PackedSurface : register(t0, space2);
VK_BINDING(2, 2) Texture2D<float4> Normals : register(t2, space2);
VK_BINDING(1, 2) VK_IMAGE_FORMAT("r32f") RWTexture2D<float> Error : register(u1, space2);

[shader("compute")]
[numthreads(8, 8, 1)]
void CSMain(uint3 thread : SV_DispatchThreadID) {
    uint x = thread.x, y = thread.y;
    bool lava = (x & 31) == 31;
    float4 sampleValue = PackedSurface.Load(int3(thread.xy, 0));
    uint code = urpChannelsCode(sampleValue.y);
    float frost = urpFrostSheen((x + 1) / 256.0, (y + 1) / 224.0);
    UrpSurface s = urpSurfaceFromBuffer(float4(1, .5, .25, 1), .5, code, frost);
    float error = abs(urpBlockLevel(code) - (lava ? -2 : (x & 31) / 30.0));
    error += abs(s.coat - (lava ? 0 : (x >> 5) / 7.0));
    error += abs(s.transmission - (lava ? 0 : ((y >> 1) & 7) / 7.0));
    float expectedSheen = y >= 112 && ((y / 2) % 8 == 0) ? .38 : .25 * ((x + 1) / 256.0) * ((y + 1) / 224.0);
    error += abs(s.sheen - (!lava && (y & 1) ? expectedSheen : 0));
    error += abs(s.occlusion - ((y >> 4) % 7) / 6.0);
    if ((sampleValue.y < 0) != (lava || y >= 112)) error = 1;
    if (y < 192) {
        if (!urpHasSurface(sampleValue.x, 11.25) || urpHasCoverage(sampleValue.x)) error = 1;
    } else {
        if (!urpHasCoverage(sampleValue.x) || urpHasCoverage(-sampleValue.x)) error = 1;
        uint2 coverage = uint2(round(urpCoverage(sampleValue.x) * float2(255, 31)));
        if (any(coverage != uint2(x, y - 192))) error = 1;
    }
    float4 normals = Normals.Load(int3(thread.xy, 0));
    float3 axis = 0;
    axis[(x / 2) % 3] = (x % 2) ? 1 : -1;
    if (any(abs(urpLoadNormal(normals.xy) - axis) > 1e-6)) error = 1;
    float z = (y + .5) / 112.0 - 1;
    float phi = (x + .5) * 6.283185307 / 256;
    float3 direction = float3(float2(cos(phi), sin(phi)) * sqrt(1 - z * z), z);
    // Bound error to one degree even near the octahedral fold.
    if (dot(urpLoadNormal(normals.zw), direction) < cos(3.14159265 / 180)) error = 1;
    uint i = x + 256 * y;
    float3 curve = (float3(i % 2047, i % 255, (i * 137) % 2047) - float3(1023, 127, 1023)) / float3(1023, 127, 1023);
    float3 expected = curve * abs(curve) * float3(1, .125, 1);
    float3 value = urpUnpackBend(sampleValue.zw);
    if (any(!isfinite(value)) || any(abs(value - expected) > 1e-6)) error = 1;
    Error[thread.xy] = error;
}
