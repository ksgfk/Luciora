#include "urp/scattering.hlsli"
VK_BINDING(0, 2) VK_IMAGE_FORMAT("rgba16f") RWTexture2D<float4> Result : register(u0, space2);
VK_BINDING(1, 2) Texture2D<float4> TransmittanceLUT : register(t1, space2);

groupshared float3 Incident[32];
groupshared float3 Scattered[32];

// The atmosphere and ground are rotationally symmetric. Four azimuth
// midpoints have just two distinct cosines, sharing one radial integral.
float2 solarCosines(float2 meridian, float2 sun) {
    float2 up = normalize(meridian);
    return up.y * sun.y + up.x * sun.x * rsqrt(2.0) * float2(-1, 1);
}

float3 meanBeam(float h, float2 cosine) {
    return .5 * (urpDiskBeam(TransmittanceLUT, h, cosine.x, urpSunRadius()) +
                 urpDiskBeam(TransmittanceLUT, h, cosine.y, urpSunRadius()));
}

[shader("compute")]
[numthreads(32, 1, 1)]
void CSMain(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    float2 uv = group.xy / (URP_MULTIPLE_SIZE - 1);
    float h = 100 * uv.y * uv.y;
    float2 origin = float2(0, URP_GROUND + h);
    float2 sun = urpMeridian(urpMultiCosine(2 * uv.x - 1)).xy;
    // Split at the tangent to keep the discontinuous ground term out
    // of the sky integral. In each interval d(mu) = 2 * span * u du.
    float limb = -sqrt(urpTangent2(h)) / origin.y;
    float span = (lane < 16 ? -1 : 1) - limb;
    float u = ((lane & 15) + .5) / 16;
    float2 ray = urpMeridian(limb + span * u * u).xy;
    float weight = abs(span) * u / 16;
    bool ground;
    float path = urpAirPath(h, ray.y, ground);
    float3 response = 0, returned = 0, t = 1;
    float start = 0;
    const uint steps = 20;
    [loop]
    for (uint i = 1; i <= steps; ++i) {
        // Shorter intervals at the dense end of either path.
        float x = i / float(steps);
        float end = path * x * (ground ? 2 - x : x);
        float middle = .5 * (end + start);
        float altitude = urpRayHeight(h, ray.y, middle);
        UrpAir air = urpAir(altitude);
        float3 beam = meanBeam(altitude, solarCosines(origin + ray * middle, sun));
        float3 fraction = t * (air.rayleigh + air.mie) * urpSourceIntegral(air.extinction, end - start);
        response += beam * fraction * URP_INV_4PI;
        returned += fraction;
        t *= exp(-air.extinction * (end - start));
        start = end;
    }
    if (ground) {
        float2 cosine = saturate(solarCosines(origin + ray * path, sun));
        float3 irradiance = cosine.x * urpDiskBeam(TransmittanceLUT, 0, cosine.x, urpSunRadius()) +
                            cosine.y * urpDiskBeam(TransmittanceLUT, 0, cosine.y, urpSunRadius());
        response += t * irradiance * (.5 * .18 / 3.14159265);
        returned += t * .18;
    }
    Incident[lane] = response * weight;
    Scattered[lane] = returned * weight;
    [unroll]
    for (uint stride = 16; stride > 0; stride >>= 1) {
        GroupMemoryBarrierWithGroupSync();
        if (lane < stride) {
            Incident[lane] += Incident[lane + stride];
            Scattered[lane] += Scattered[lane + stride];
        }
    }
    // Sum all higher orders as a geometric series of mean return ratios.
    if (lane == 0) Result[group.xy] = float4(Incident[0] / max(.0001, 1 - Scattered[0]), 1);
}
