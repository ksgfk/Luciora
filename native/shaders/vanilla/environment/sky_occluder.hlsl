#include "common/mc_transforms.hlsli"
#include "common/mc_screenquad.hlsli"

VK_BINDING(2, 2) cbuffer SkyOccluderInfo : register(b2, space2) {
    float OcclusionStartAngle;
    float OcclusionEndAngle;
};

struct SkyPixel {
    float4 position : SV_Position;
    float3 direction : TEXCOORD0;
};

// Solve ProjMat * (point, 1) = w * (ndc, 1) in homogeneous coordinates.
float3 unproject(float3 ndc) {
    float4 x = ProjMat[0] - ndc.x * ProjMat[3];
    float4 y = ProjMat[1] - ndc.y * ProjMat[3];
    float4 z = ProjMat[2] - ndc.z * ProjMat[3];
    float3 yz = cross(y.xyz, z.xyz);
    return -(x.w * yz + y.w * cross(z.xyz, x.xyz) + z.w * cross(x.xyz, y.xyz)) / dot(x.xyz, yz);
}

[shader("vertex")]
SkyPixel VSMain(uint vertex : SV_VertexID) {
    SkyPixel output;
    float2 ndc = mcScreenQuad(vertex, output.position) * 2 - 1;
    output.position.z = 1;
    output.direction = unproject(float3(ndc, 0)) - unproject(float3(ndc, 1));
    return output;
}

[shader("pixel")]
float4 PSMain(SkyPixel input) : SV_Target0 {
    float3 direction = normalize(mul(input.direction, (float3x3)ModelViewMat));
    float angle = degrees(asin(clamp(direction.y, -1, 1)));
    return float4(ColorModulator.rgb, smoothstep(OcclusionStartAngle, OcclusionEndAngle, angle));
}
