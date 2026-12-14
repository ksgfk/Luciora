#pragma radray_keyword_group RESOLVE "DIRECT" "DIRECT_CONTACT" "INDIRECT" "INDIRECT_CONTACT"
#define DIRECT 0
#define DIRECT_CONTACT 1
#define INDIRECT 2
#define INDIRECT_CONTACT 3
#include "screen.hlsli"
#include "urp/deferred.hlsli"
#include "urp/atmosphere.hlsli"
VK_BINDING(0, 2) Texture2D<float> DepthPyramid : register(t0, space2);
VK_BINDING(1, 2) Texture2D<float4> Shading : register(t1, space2);
VK_BINDING(2, 2) Texture2D<float4> BaseReflectance : register(t2, space2);
VK_BINDING(3, 2) Texture2D<float2> SurfaceDistance : register(t3, space2);
VK_BINDING(4, 2) Texture2D<float4> SceneColor : register(t4, space2);
#define URP_DEFERRED_LIGHTS
#if RESOLVE == DIRECT_CONTACT || RESOLVE == INDIRECT_CONTACT
#define URP_LOCAL_CONTACT
#endif
#include "urp/local.hlsli"
#include "urp/directional.hlsli"

[shader("vertex")]
ScreenPixel VSMain(uint vertex : SV_VertexID) {
    return screenVertex(vertex);
}

[shader("pixel")]
float4 PSMain(ScreenPixel input) : SV_Target0 {
    int3 pixel = int3(input.position.xy, 0);
    float2 stamp = SurfaceDistance.Load(pixel);
    float4 scene = SceneColor.Load(pixel);
    if (stamp.x <= 0 || !urpHasCoverage(scene.a)) return scene;
    float3 p = urpPosition(float3(input.position.xy, DepthPyramid.Load(pixel)));
    float distance = length(p);
    if (!urpHasSurface(stamp.x, distance)) return scene;
    float2 coverage = urpCoverage(scene.a);
    float4 attributes = Shading.Load(pixel);
    float3 n = urpLoadNormal(attributes.xy);
    uint channels = urpChannelsCode(stamp.y);
    UrpSurface surface = urpSurfaceFromBuffer(BaseReflectance.Load(pixel), attributes.b, channels, urpFrostSheen(n.y, Wetness));
    float3 lighting = urpDirectional(surface, p, n, attributes.a, coverage.y);
    if (LightCount) lighting += urpClusterLighting(p, n, surface, urpBlockLevel(channels));
#if RESOLVE == INDIRECT || RESOLVE == INDIRECT_CONTACT
    // A negative code owns an unattenuated surface sample. Forward
    // geometry has already traversed the medium and keeps its alpha.
    return float4(scene.rgb + lighting, -scene.a);
#else
    return float4(urpAerial(scene.rgb + lighting, p, coverage.x), 1);
#endif
}
