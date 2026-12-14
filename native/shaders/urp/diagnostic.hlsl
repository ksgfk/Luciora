#include "urp/deferred.hlsli"
#include "urp/clusters.hlsli"
#include "urp/world_volume.hlsli"
#include "urp/shadow.hlsli"
#include "screen.hlsli"
#include "urp/reactive.hlsli"

VK_BINDING(0, 2) Texture2D<float4> Channel : register(t0, space2);
VK_BINDING(1, 2) Texture2D<float4> Auxiliary : register(t1, space2);
VK_BINDING(2, 2) Texture2D<float4> Composite : register(t2, space2);
VK_BINDING(3, 2) Texture2D<float> SceneDepth : register(t3, space2);

struct DebugParameters {
    float2 invTarget;
    uint mode;
    uint available;
};
VK_PUSH_CONSTANT ConstantBuffer<DebugParameters> Inspect : register(b1);

[shader("vertex")]
ScreenPixel VSMain(uint vertex : SV_VertexID) {
    return screenVertex(vertex);
}

float3 diagnostic(uint2 xy) {
    if (!Inspect.available) return 0;
    int3 pixel = int3(xy, 0);
    float depth = SceneDepth.Load(pixel);
    float3 p = urpPosition(float3(xy + .5, max(depth, 1e-6)));
    if (Inspect.mode <= 3) {
        if (!depth || !urpHasSurface(Auxiliary.Load(pixel).r, length(p))) return 0;
        float4 attr = Channel.Load(pixel);
        if (Inspect.mode == 1) return attr.rgb * attr.rgb;
        if (Inspect.mode == 2) return .5 + .5 * urpLoadNormal(attr.xy);
        UrpSurface material = urpSurfaceFromBuffer(Composite.Load(pixel), attr.b, urpChannelsCode(Auxiliary.Load(pixel).g), urpFrostSheen(urpLoadNormal(attr.xy).y, Wetness));
        return float3(attr.b, dot(material.f0, float3(.2126, .7152, .0722)), attr.a);
    }
    if (Inspect.mode == 4) {
        float4 velocity = Channel.Load(pixel);
        float2 v = velocity.xy * OutputRect.xy;
        return float3(.5 + .5 * v / (1 + abs(v)), velocity.z == 0 ? 1 : 0);
    }
    if (Inspect.mode == 5) {
        float translucent = urpTranslucency(Auxiliary.Load(pixel).rgb, Composite.Load(pixel).rgb);
        return float3(Channel.Load(pixel).w, translucent, max(Channel.Load(pixel).w, translucent));
    }
    if (Inspect.mode == 6) {
        if (!depth || !LightCount) return 0;
        UrpLightCursor cursor = urpLightsAt(p, false);
        uint count = 0, id;
        while (urpNextLight(cursor, id)) ++count;
        if (!count) return 0;
        float n = log2(float(count) + 1);
        return saturate(float3((n - 3) / 3, 1 - abs(n - 3) / 3, 1 - n / 4));
    }
    if (Inspect.mode <= 9) {
        float4 tap = Channel.Load(int3(xy >> 1, 0));
        if (Inspect.mode == 7) return tap.z;
        if (Inspect.mode == 8) return .5 + .5 * urpDecodeNormal(tap.xy);
        return 8 * tap.rgb / (1 + 8 * tap.rgb);
    }
    if (Inspect.mode == 10) {
        float3 reflection = Channel.Load(pixel).rgb;
        return reflection / (1 + reflection);
    }
    if (Inspect.mode == 11) return Channel.Load(pixel).r;
    if (Inspect.mode == 12) {
        uint w, h, mips;
        Channel.GetDimensions(0, w, h, mips);
        uint lod = min(4u, mips - 1);
        Channel.GetDimensions(lod, w, h, mips);
        uint2 texel = min(uint2(w - 1, h - 1), uint2((xy + .5) * ViewportRect.zw * uint2(w, h)));
        float nearest = Channel.Load(int3(texel, lod)).x;
        return nearest > 0 ? 1 - saturate(log2(1 + length(urpPosition(float3(xy + .5, nearest)))) / 9) : 0;
    }
    if (Inspect.mode == 13) {
        uint slice = uint(clamp(ceil(urpFogCoordinate(mul(ViewProj, float4(p, 1)).w)), 1, 64));
        uint2 cell = urpFogOrigin(slice - 1) + uint2((xy + .5) * ViewportRect.zw * URP_FOG_GRID.xy);
        float3 scatter = Channel.Load(int3(cell, 0)).rgb;
        return 5 * scatter / (1 + 5 * scatter);
    }
    if (!depth) return 0;
    float4 attributes = Channel.Load(pixel);
    float3 normal = urpLoadNormal(attributes.xy);
    if (Inspect.mode == 14) return urpShadow(p, normal);
    float2 stamp = Auxiliary.Load(pixel).rg;
    bool terrain = urpHasSurface(stamp.r, length(p));
    if (Inspect.mode == 15) return urpColumnAt(p + (terrain ? .005 * normal : 0)).depth / 16;
    if (!terrain) return 0;
    if (Inspect.mode == 16) return attributes.a;
    return urpBlockSample(urpChannelsCode(stamp.g));
}

[shader("pixel")]
float4 PSMain(ScreenPixel input) : SV_Target0 {
    uint2 xy = min(uint2(ViewportRect.xy) - 1, uint2(input.position.xy * Inspect.invTarget * ViewportRect.xy));
    return float4(saturate(diagnostic(xy)), 1);
}
