#ifndef LUCIORA_URP_GLINT
#define LUCIORA_URP_GLINT
#include "urp/atmosphere.hlsli"

// The texture supplies the film coverage and the moving groove direction. Evaluate
// optical path difference at RGB wavelengths, attenuating unresolved interference.
float3 urpGlint(float3 mask, float2 uv, float3 p, float3 n, float alpha) {
    float3 v = urpSafeUnit(-p);
    float3 h = urpSafeUnit(v + KeyDirectionStars.xyz);
    float angle = abs(dot(n, v));
    float3 tx = ddx_fine(p) * ddy_fine(uv.y) - ddy_fine(p) * ddx_fine(uv.y);
    float3 t = urpSafeUnit(tx - n * dot(n, tx));
    float across = dot(h, t);
    float alignment = exp2(-18 * across * across);
    const float index = 1.46;
    float cosFilm = sqrt(1 - (1 - angle * angle) / (index * index));
    float coverage = max(mask.r, max(mask.g, mask.b));
    float thickness = 320 + 145 * coverage;
    float3 phase = 12.5663706 * index * thickness * cosFilm / float3(610, 550, 460);
    float3 width = fwidth(phase);
    float3 response = .5 - .5 * cos(phase) * exp(-width * width / 24);
    float3 structure = lerp(mask, coverage * response, .56);
    float edge = 1 - angle;
    return structure * (saturate(alpha) * (1 + alignment + edge * edge));
}
#endif
