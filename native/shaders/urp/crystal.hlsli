#ifndef LUCIORA_URP_CRYSTAL
#define LUCIORA_URP_CRYSTAL
#include "urp/atmosphere.hlsli"
#include "urp/brdf.hlsli"
#include "urp/waves.hlsli"

// A hexagonal cross section is the Voronoi cell of the two interleaved
// rectangular lattices. The support plane with maximum height is the facet.
float2 urpPrism(float2 p, out float2 side, out float towardRim) {
    const float2 period = float2(1, 1.73205081);
    float2 a = (frac(p / period + .5) - .5) * period;
    float2 b = (frac(p / period) - .5) * period;
    float2 q = dot(a, a) < dot(b, b) ? a : b;
    const float2 inclined = float2(.5, .8660254);
    float diagonal = dot(abs(q), inclined);
    side = abs(q.x) > diagonal ? float2(1, 0) : inclined;
    side *= float2(q.x < 0 ? -1 : 1, q.y < 0 ? -1 : 1);
    towardRim = saturate(2 * max(abs(q.x), diagonal));
    return p - q;
}

// The growth axis comes from the block state, not the orientation of the
// two crossed quads. Refract into a second lattice of buried growth bands.
void urpAmethyst(inout UrpSurface s, uint material, uint fluid, float3 p, inout float3 n) {
    uint growth = (material >> 18) & 7;
    float3 up = abs(n.y) > .9 ? float3(0, 0, 1) : float3(0, 1, 0);
    if (growth) {
        uint axis = (growth - 1) >> 1;
        float3 direction = float3(axis == 0, axis == 1, axis == 2);
        if (abs(dot(n, direction)) < .9) up = (growth & 1) ? direction : -direction;
    }
    float3 tangent = urpSafeUnit(cross(up, n));
    float3 bitangent = cross(n, tangent);
    float3 local = p + CameraFraction - .001 * n;
    int3 block = CameraBlock + int3(floor(local));
    float3 delta = frac(local) - .5;
    float2 uv = float2(dot(delta, tangent), dot(delta, bitangent));
    int2 seed = block.xz + block.y * int2(37, 103);
    float angle = 6.2831853 * urpHash(seed) * (growth ? 1.0 / 24 : 1);
    float2 a = float2(cos(angle), sin(angle));
    float2 b = float2(-a.y, a.x);
    float3 u = a.x * tangent + a.y * bitangent;
    float3 v = b.x * tangent + b.y * bitangent;
    // More elongated crystals on the free-standing buds than in the wall.
    float2 spacing = growth ? float2(.16, .42) : float2(.19, .19);
    float2 q = float2(dot(uv, a), dot(uv, b)) / spacing;
    float2 side;
    float rim;
    float2 site = urpPrism(q, side, rim);
    float height = spacing.x * lerp(.075, .21, urpHash(seed + int2(round(site * 8))));
    float3 slope = u * side.x + v * side.y * (spacing.x / spacing.y);
    float gradient = 2 * height / spacing.x;
    float distance = length(p);
    float3 incident = urpSafeUnit(p);
    float nv = saturate(-dot(n, incident));
    float footprint = 2 * distance / max(1, ViewportRect.y * abs(Proj[1][1]) * nv);
    float samples = footprint / spacing.x;
    float resolved = (1 - smoothstep(.1, .65, samples)) * smoothstep(.1, .5, nv);
    float3 flat = n;
    n = urpSafeUnit(flat + gradient * resolved * slope);
    // Transfer subpixel orientation variance into the GGX distribution.
    // The six sides have mean squared projection of 1/2 on each axis.
    float alpha = s.roughness * s.roughness;
    float variance = .5 * gradient * gradient * (1 - resolved * resolved);
    s.roughness = sqrt(sqrt(saturate(alpha * alpha + variance)));
    float outside = (fluid & URP_CONTAINED) ? 1.333 : 1;
    const float quartz = (1.544 + 1.553) * .5;
    float f = (quartz - outside) / (quartz + outside);
    urpOptics(s, uint(round(f * f * 255)));
    if (resolved <= 0) return;
    float3 ray = refract(incident, n, outside / quartz);
    float depth = spacing.x * .5 + (1 - rim) * height;
    float travel = depth / max(.2, -dot(flat, ray));
    float2 buried = q + travel * float2(dot(ray, u), dot(ray, v)) / spacing;
    float edge;
    urpPrism(buried, side, edge);
    // A narrow scattering inclusion on a buried boundary. Integrate the
    // line over the pixel footprint and attenuate its return through quartz.
    float width = .04 + samples;
    float scatter = (1 - smoothstep(0, width, 1 - edge)) * (.04 / width);
    float3 through = pow(max(.001, s.albedo), 2 * travel / spacing.x);
    s.albedo = lerp(s.albedo, sqrt(through), resolved);
    s.albedo += (1 - s.albedo) * through * (resolved * scatter);
}
#endif
