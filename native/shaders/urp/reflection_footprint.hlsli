#ifndef LUCIORA_REFLECTION_FOOTPRINT
#define LUCIORA_REFLECTION_FOOTPRINT
#include "common/per_view.hlsli"

// Project the median slope disk of GGX (radius alpha) onto the receiver.
// xy and zw are the two principal radius vectors in pixels. The caller's
// quadrature bounds each axis independently of the other.
float4 urpReflectionAxes(float3 crossing, float2 slope, float3 q, float travel, float3 r, float3 n, float alpha, float limit) {
    float2 ndc = crossing.xy * 2 - 1;
    float3 w = ViewProj[3].xyz;
    float depth = dot(ViewProj[3], float4(q, 1));
    // Differentials of pixel x,y and device depth, up to a common clip W.
    float3 x = .5 * ViewportRect.x * (ViewProj[0].xyz - ndc.x * w);
    float3 y = .5 * ViewportRect.y * (ViewProj[1].xyz - ndc.y * w);
    float3 plane = ViewProj[2].xyz - crossing.z * w - slope.x * x - slope.y * y;

    // Implicit differentiation of plane(q + dr*t + r*dt) = 0 removes dt.
    // Keep the common denominator until after taking the singular values.
    float incidence = dot(plane, r);
    x = x * incidence - plane * dot(x, r);
    y = y * incidence - plane * dot(y, r);
    // For a tangent perturbation h of the mirror normal,
    // dr = 2 ((n.r) h - (r.h) n). Both rows now lie in the tangent plane.
    float cosine = dot(n, r);
    x = cosine * x - dot(n, x) * r;
    y = cosine * y - dot(n, y) * r;
    float2 difference = float2(dot(x, x) - dot(y, y), 2 * dot(x, y));
    float spread = length(difference);
    float2 axis = difference.x >= 0 ? float2(difference.x + spread, difference.y)
                                    : float2(difference.y, spread - difference.x);
    axis = spread > 1e-16 ? normalize(axis) : float2(1, 0);
    float2 minor = float2(-axis.y, axis.x);
    // Evaluate each norm directly to retain the short axis at grazing angles.
    float2 radii = float2(length(axis.x * x + axis.y * y), length(minor.x * x + minor.y * y));
    float scale = 2 * alpha * travel / max(1e-10, abs(depth * incidence));
    radii = min(limit, radii * scale);
    return float4(axis * radii.x, minor * radii.y);
}
#endif
