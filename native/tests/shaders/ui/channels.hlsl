#include "screen.hlsli"
#include "urp/atmosphere.hlsli"
#include "urp/surface_channels.hlsli"
#include "urp/foliage_motion.hlsli"

[shader("vertex")]
ScreenPixel VSMain(uint id : SV_VertexID) { return screenVertex(id); }

[shader("pixel")]
float4 PSMain(ScreenPixel input, out float4 shading : SV_Target1) : SV_Target0 {
    uint2 p = uint2(input.position.xy);
    UrpSurface s = (UrpSurface)0;
    s.coat = (p.x / 32) / 7.0;
    bool fibre = p.y >= 112 && p.y % 2 == 1 && (p.y & 14) == 0;
    s.sheen = fibre ? .38 : p.y % 2 ? urpFrostSheen((p.x + 1) / 256.0, (p.y + 1) / 224.0) : 0;
    s.transmission = ((p.y / 2) % 8) / 7.0;
    s.occlusion = ((p.y / 16) % 7) / 6.0;
    bool lava = p.x % 32 == 31;
    uint kind = lava ? URP_LAVA : p.y >= 112 ? 2048u : 0;
    uint i = p.x + 256 * p.y;
    float3 delta = float3((i % 2047) / 1023.0 - 1, (i % 255) / 127.0 - 1, ((i * 137) % 2047) / 1023.0 - 1);
    delta = delta * abs(delta) * float3(1, .125, 1);
    float3 n = 0;
    n[(p.x >> 1) % 3] = (p.x & 1) ? 1 : -1;
    float2 uv = (float2(p) + .5) / float2(256, 224);
    float z = uv.y * 2 - 1;
    float theta = 6.283185307 * uv.x;
    float3 test = float3(float2(cos(theta), sin(theta)) * sqrt(1 - z * z), z);
    shading = float4(urpStoreNormal(n), urpStoreNormal(test));
    float data = p.y < 192 ? 11.25 : urpPackCoverage(p.x / 255.0, (p.y - 192) / 31.0);
    return float4(data, urpPackChannels(s, lava ? 1 : (p.x % 32) / 30.0, kind), urpPackBend(delta));
}
