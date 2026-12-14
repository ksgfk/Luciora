#include "urp/atmosphere.hlsli"
VK_BINDING(0, 2) VK_IMAGE_FORMAT("rgba32f") RWTexture2D<float4> Result : register(u0, space2);

[shader("compute")]
[numthreads(8, 8, 1)]
void CSMain(uint3 cell : SV_DispatchThreadID) {
    uint w, h;
    Result.GetDimensions(w, h);
    float2 xz = (cell.xy + .5 - .5 * float2(w, h)) * URP_CLOUD_TEXEL;
    float y = urpCloudBase() - CameraBlock.y;
    float3 p = float3(xz.x, y, xz.y);
    float3 up = float3(0, URP_CLOUD_THICKNESS, 0);
    Result[cell.xy] = float4(urpCloudShade(p - up), urpCloudShade(p + up * .25),
                              urpCloudShade(p + up * .5), urpCloudShade(p + up));
}
