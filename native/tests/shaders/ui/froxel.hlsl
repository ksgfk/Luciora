#include <core/platform.hlsli>
VK_BINDING(0, 2) VK_IMAGE_FORMAT("rgba16f") RWTexture3D<float4> Field : register(u0, space2);

[shader("compute")]
[numthreads(8, 4, 4)]
void CSMain(uint3 cell : SV_DispatchThreadID) {
    if (cell.y < 90)
        Field[cell] = cell.x == 158 && cell.z >= 32 ? float4(0, 0, 0, -65504) : float4(.01, .005, .0025, .01);
}
