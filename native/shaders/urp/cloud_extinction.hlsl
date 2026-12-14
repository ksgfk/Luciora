#include "urp/clouds.hlsli"

VK_BINDING(0, 2) VK_IMAGE_FORMAT("rgba16f") RWTexture2D<float4> Result : register(u0, space2);

[shader("compute")]
[numthreads(8, 8, 1)]
void CSMain(uint3 thread : SV_DispatchThreadID) {
    uint w, h;
    Result.GetDimensions(w, h);
    if (any(thread.xy >= uint2(w, h))) return;
    float2 center = urpCloudGridOrigin(urpCloudCenter());
    float2 texel = (thread.xy + .5) - .5 * float2(w, h);
    float2 middle = (center + texel * URP_CLOUD_TEXEL) / 128 + urpWind();
    float2 stepXZ = urpCloudSlope() * (URP_CLOUD_THICKNESS / 128);
    // Integrate towards the base. Grazing light travels farther per unit of
    // height and needs extra horizontal samples to resolve the same features.
    float cosine = max(.035, KeyDirectionStars.y);
    uint samples = uint(ceil(min(16, 4 / cosine)));
    float stepY = .25 / samples;
    float opticalStep = cloudExtinction() * URP_CLOUD_THICKNESS * stepY / cosine;
    float4 column = 0;
    float sum = 0;
    [unroll]
    for (int band = 3; band >= 0; --band) {
        [loop]
        for (uint i = 0; i < samples; ++i) {
            float y = .25 * band + (i + .5) * stepY;
            float3 p = float3(middle + (y - .5) * stepXZ, y);
            sum += cloudDensity(p, true) * opticalStep;
        }
        column[band] = sum;
    }
    Result[thread.xy] = column;
}
