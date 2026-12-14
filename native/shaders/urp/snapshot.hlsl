#include "urp/atmosphere.hlsli"
#include "screen.hlsli"

VK_BINDING(0, 2) Texture2D<float> SceneDepth : register(t0, space2);
VK_BINDING(1, 2) Texture2D<float4> SceneColor : register(t1, space2);

#ifdef LC_MOTION
#include "urp/deferred.hlsli"
#include "urp/foliage_motion.hlsli"
VK_BINDING(2, 2) Texture2D<float4> SurfaceDistance : register(t2, space2);
struct Parameters {
    float3 cameraMotion;
    uint hasSurface;
};
VK_PUSH_CONSTANT ConstantBuffer<Parameters> Reproject : register(b1);
#endif

[shader("vertex")]
ScreenPixel VSMain(uint vertex : SV_VertexID) {
    return screenVertex(vertex);
}

[shader("pixel")]
float4 PSMain(ScreenPixel input
#ifdef LC_MOTION
              , out float4 motion : SV_Target1
#endif
              ) : SV_Target0 {
    int3 pixel = int3(input.position.xy, 0);
    float depth = SceneDepth.Load(pixel);
    float3 p = urpPosition(float3(input.position.xy, depth > 0 ? depth : .5));
    float distance = depth == 0 ? 2048 : min(2048, length(p));
#ifdef LC_MOTION
    float4 stamp = Reproject.hasSurface ? SurfaceDistance.Load(pixel) : 0;
    bool terrain = urpHasSurface(stamp.x, distance);
    float3 q = depth > 0 ? p + Reproject.cameraMotion : urpSafeUnit(p);
    if (terrain) q += urpDeformation(stamp);
    float4 clip = mul(PrevViewProj, float4(q, depth > 0 ? 1 : 0));
    float2 uv = (input.position.xy - JitterOffset) * ViewportRect.zw;
    float2 previous = .5 + .5 * clip.xy / max(1e-6, clip.w);
    float reactive = terrain && stamp.y < 0 ? .57 : 0;
    motion = float4(clip.w > 0 ? previous - uv : 0, depth > 0 ? min(1024, length(q)) : 2048, clip.w > 0 ? reactive : 1);
#endif
    return float4(SceneColor.Load(pixel).rgb, distance);
}
