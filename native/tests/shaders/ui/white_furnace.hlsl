#include "urp/atmosphere.hlsli"
#include "urp/brdf.hlsli"

VK_BINDING(0, 2) VK_IMAGE_FORMAT("rgba32f") RWTexture2D<float4> Result : register(u0, space2);

// Independent uniform solid-angle quadrature over the actual direct-light shader.
[shader("compute")]
[numthreads(5, 4, 1)]
void CSMain(uint3 thread : SV_DispatchThreadID) {
    float nv = saturate((7 + thread.x * 14) / 63.0);
    float r = saturate((30 + (thread.y % 4) * 11) / 63.0);
    float3 v = float3(sqrt(saturate(1 - nv * nv)), 0, nv);
    UrpSurface mirror = (UrpSurface)0;
    mirror.metal = 1;
    mirror.f0 = 1;
    mirror.roughness = r;
    UrpSurface dielectric = (UrpSurface)0;
    dielectric.albedo = 1;
    dielectric.roughness = r;
    dielectric.f0 = float3(5, 10, 128) / 255;
    bool coated = thread.y >= 16;
    bool transmitting = (thread.y >= 8 && thread.y < 16) || thread.y >= 20;
    if (coated) dielectric.coat = 1;
    if (transmitting) dielectric.transmission = (thread.y < 12 || coated) ? (4.0 / 7) : 1;
    bool cloth = thread.y >= 36;
    if (cloth) {
        coated = thread.y >= 40 && thread.y < 44 || thread.y >= 48;
        transmitting = thread.y >= 52;
        dielectric.transmission = transmitting ? 4.0 / 7 : 0;
        dielectric.coat = coated ? 1 : 0;
        dielectric.sheen = transmitting ? .38 : 1;
        float widths[] = {10, 20, 38, 61};
        dielectric.roughness = widths[thread.y % 4] / 63;
        if (thread.y >= 44) dielectric.albedo = float3(.08, .35, .73);
    } else if (thread.y >= 28) {
        dielectric.albedo = float3(.08, .35, .73);
        dielectric.transmission = thread.y >= 32 ? 5.0 / 7 : 0;
    } else if (thread.y >= 24) {
        dielectric.coat = 0;
        UrpResponse bare = urpResponse(dielectric, nv);
        dielectric.coat = 1;
        UrpResponse film = urpResponse(dielectric, nv);
        dielectric.coat = 3.0 / 7;
        UrpResponse mixture = urpResponse(dielectric, nv);
        float3 total = film.diffuse + film.base + film.coat;
        float3 error = abs(lerp(bare.diffuse, film.diffuse, dielectric.coat) - mixture.diffuse) +
                       abs(lerp(bare.base, film.base, dielectric.coat) - mixture.base) +
                       abs(mixture.coat - film.coat * dielectric.coat);
        Result[thread.xy] = float4(max(abs(total.x - 1), max(abs(total.y - 1), abs(total.z - 1))), film.coat,
                                   max(error.x, max(error.y, error.z)),
                                   max(max(0, film.base.y - bare.base.y * (1 - film.coat)),
                                       abs(bare.diffuse.y + bare.base.y - 1)));
        return;
    }
    float3 integral = 0;
    float transmitted = 0;
    float directTransmission = 0;
    float reciprocalError = 0;
    [loop]
    for (int i = 0; i < 192; ++i) {
        float nl = (i + .5) / 192;
        // Resolve the narrow coat peak by concentrating a cubic quadrature
        // about its specular direction. Weights include both Jacobians.
        float row = 1;
        if (coated) {
            float t = nl * 2 - 1;
            float span = t < 0 ? nv : (1 - nv);
            row = 6 * t * t * span;
            nl = nv + t * t * t * span;
        }
        float3 sum = 0;
        [loop]
        for (int j = 0; j < 256; ++j) {
            float2 xy;
            float angle = (j + .5) / 256;
            float weight = row;
            if (coated) {
                float x = angle * 2 - 1;
                angle = .5 * (1 + x * x * x);
                weight *= 3 * x * x;
            }
            sincos(angle * 6.28318530718, xy.y, xy.x);
            float3 direction = float3(xy * sqrt(1 - nl * nl), nl);
            if (thread.y < 4)
                sum += urpDirect(mirror, float3(0, 0, 1), v, direction);
            else {
                sum += weight * urpDirect(dielectric, float3(0, 0, 1), v, direction);
                if (transmitting) {
                    direction.z *= -1;
                    float3 back = weight * urpDirect(dielectric, float3(0, 0, 1), v, direction);
                    transmitted += back.y;
                    sum += back;
                    if (thread.y >= 20 && thread.y < 24) {
                        // Isolate the first transmission under the film.
                        UrpSurface bare = dielectric;
                        bare.coat = 0;
                        float tv = 1 - urpCoatAlbedo(urpEnergy(nv, URP_COAT_WIDTH));
                        float tl = 1 - urpCoatAlbedo(urpEnergy(nl, URP_COAT_WIDTH));
                        directTransmission += weight * tv * tl * urpDirect(bare, float3(0, 0, 1), v, direction).y;
                        float3 reverse = weight * urpDirect(dielectric, float3(0, 0, -1), direction, v);
                        float3 discrepancy = abs(nv * back - nl * reverse);
                        reciprocalError = max(reciprocalError, max(discrepancy.x, max(discrepancy.y, discrepancy.z)));
                    }
                }
            }
        }
        integral += sum;
    }
    if (thread.y >= 20 && thread.y < 24)
        Result[thread.xy + uint2(0, 16)] = float4(directTransmission * (2.0 / (192 * 256)), reciprocalError, 0, 0);
    float4 e = urpEnergy(nv, r);
    integral *= 2.0 / (192 * 256);
    if (thread.y >= 28) {
        UrpResponse film = urpResponse(dielectric, nv);
        float3 expected = film.diffuse + film.base + film.coat;
        float3 error = abs(integral - expected);
        Result[thread.xy + uint2(0, cloth ? 4 : 0)] = float4(integral, max(error.x, max(error.y, error.z)));
    } else if (thread.y < 4)
        Result[thread.xy] = float4(e.x, e.z, urpEnvironmentResponse(1, e).x, integral.x);
    else
        Result[thread.xy] = float4(integral, transmitted * (2.0 / (192 * 256)));
}
