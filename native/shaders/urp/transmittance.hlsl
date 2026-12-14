#include "urp/scattering.hlsli"
VK_BINDING(0, 2) VK_IMAGE_FORMAT("rgba16f") RWTexture2D<float4> Result : register(u0, space2);

[shader("compute")]
[numthreads(8, 8, 1)]
void CSMain(uint3 thread : SV_DispatchThreadID) {
    uint2 size;
    Result.GetDimensions(size.x, size.y);
    if (any(thread.xy >= size)) return;
    float3 path = urpBeamPath(thread.xy);
    Result[thread.xy] = float4(urpColumnDensity(path), 1);
}
