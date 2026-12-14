#ifndef LUCIORA_URP_TRACE
#define LUCIORA_URP_TRACE
#include "urp/atmosphere.hlsli"

// Perspective depth is affine on a plane. A footprint at grazing incidence
// can span metres of radial distance. Recover the plane only where the
// opposing differences agree, leaving silhouette edges as discrete steps.
float2 urpPlaneSlope(Texture2D<float> depth, int2 cell, float z) {
    int2 last = int2(ViewportRect.xy) - 1;
    float2 lo = float2(depth.Load(int3(max(0, cell - int2(1, 0)), 0)),
                       depth.Load(int3(max(0, cell - int2(0, 1)), 0)));
    float2 hi = float2(depth.Load(int3(min(last, cell + int2(1, 0)), 0)),
                       depth.Load(int3(min(last, cell + int2(0, 1)), 0)));
    float2 slope = .5 * (hi - lo);
    float2 curvature = abs((hi - z) - (z - lo));
    float2 continuous = step(curvature, max(abs(slope) / 64, z / 65536));
    return slope * continuous * step(1e-9, min(lo, hi));
}

// A contact ray gets a screen-length-dependent work limit. On a
// descent the line can visit three children of a 2x2 cell, then
// revisit their parents on ascent. Bound the cost even for repeated
// discontinuities that keep the ray at the finest level.
static const uint URP_CONTACT_BUDGET = 0;

// Interpolate device depth in screen space. Reverse Z permits skipping an entire
// mip cell iff even the far endpoint is closer than its nearest occluder.
bool urpTraceRay(Texture2D<float> pyramid, float3 origin, float3 delta, float thickness, uint budget,
                 bool cone, out float2 hit, out float3 fringe, out float2 slope) {
    slope = 0;
    hit = 0;
    fringe = 0;
    float4 a = mul(ViewProj, float4(origin, 1));
    float4 b = mul(ViewProj, float4(origin + delta, 1));
    if (a.w <= .01) return false;
    if (b.w < .01) b = lerp(a, b, (a.w - .01) / (a.w - b.w));
    float3 start = a.xyz / a.w;
    float3 stepRay = b.xyz / b.w - start;
    start.xy = start.xy * .5 + .5;
    stepRay.xy *= .5;
    float2 span = abs(stepRay.xy) * ViewportRect.xy;
    float spanMax = max(span.x, span.y);
    if (spanMax < 1) return false;
    float dt = rcp(spanMax);
    float2 inverse = (step(0, stepRay.xy) * 2 - 1) / max(abs(stepRay.xy), 1e-9);
    float t = dt;
    int mip = 0;
    bool entering = true;
    int lastMip = min(7, firstbithigh(uint(max(ViewportRect.x, ViewportRect.y))));
    if (budget == URP_CONTACT_BUDGET) {
        int levels = 1 + min(lastMip, firstbithigh(uint(spanMax)));
        budget = 2 * 3 * levels;
    }
    [loop]
    for (uint i = 0; i < budget && t < 1; ++i) {
        float3 ray = start + stepRay * t;
        if (any(ray.xy <= 0) || any(ray.xy >= 1) || ray.z <= 0 || ray.z >= 1) break;
        int2 size = max(1, int2(ViewportRect.xy) >> mip);
        int2 cell = int2(ray.xy * size);
        float2 edge = (cell + step(0, stepRay.xy)) / size;
        float2 exits = (edge - ray.xy) * inverse;
        float next = min(1, t + max(0, min(exits.x, exits.y)));
        float nearest = pyramid.Load(int3(cell, mip));
        float other = start.z + stepRay.z * next;
        if (nearest > 0 && min(ray.z, other) < nearest) {
            if (mip > 0) {
                // Retain the first small cell whose front face crosses the
                // ray. A cone may cover geometry while its centre misses a
                // leaf or a narrow occluder. Other clients require exact hits.
                if (cone && fringe.z == 0 && mip <= 2 && ray.z >= nearest && stepRay.z < 0) {
                    float crossing = clamp((nearest - start.z) / stepRay.z, t, next);
                    fringe = float3(start.xy + stepRay.xy * crossing, nearest);
                }
                --mip;
                continue;
            }
            if (cone && entering) {
                float2 plane = urpPlaneSlope(pyramid, cell, nearest);
                float2 uv = (cell + .5) * ViewportRect.zw;
                float offset = nearest + dot(plane, (ray.xy - uv) * ViewportRect.xy) - ray.z;
                float rate = stepRay.z - dot(plane, stepRay.xy * ViewportRect.xy);
                float at = t + offset / min(-1e-10, rate);
                float3 crossing = start + at * stepRay;
                // A point sample can put the first inside cell one pixel
                // past the root. Accept only within this connected footprint.
                float2 separation = abs(crossing.xy * ViewportRect.xy - (cell + .5));
                if (rate < 0 && at >= 0 && at <= 1 && all(separation <= 1) &&
                    all(crossing.xy > 0) && all(crossing.xy < 1) && crossing.z > 0) {
                    int2 owner = min(int2(crossing.xy * ViewportRect.xy), size - 1);
                    // A fitted plane is not evidence of coverage. The pixel
                    // containing the root must actually carry that surface.
                    float measured = pyramid.Load(int3(owner, 0));
                    float expected = nearest + dot(plane, owner - cell);
                    float tolerance = max(nearest / 32768, max(abs(plane.x), abs(plane.y)) / 32);
                    if (measured > 0 && abs(measured - expected) <= tolerance) {
                        hit = (owner + .5) * ViewportRect.zw;
                        slope = plane;
                        fringe = crossing;
                        return true;
                    }
                }
            }
            entering = false;
            float3 surface = urpPosition(float3(ray.xy * ViewportRect.xy, nearest));
            float3 front = urpPosition(float3(ray.xy * ViewportRect.xy, max(ray.z, other)));
            if (length(front) - length(surface) <= thickness) {
                hit = (cell + .5) * ViewportRect.zw;
                if (cone) {
                    float crossing = abs(stepRay.z) > 1e-8 ? clamp((nearest - start.z) / stepRay.z, t, next) : t;
                    fringe = float3(start.xy + stepRay.xy * crossing, nearest);
                } else {
                    // In a discontinuous depth field the first occluder may
                    // start right at the cell edge. Keep this point on the
                    // ray, even if the surface lies within its thickness.
                    float crossing = stepRay.z < -1e-8 ? clamp((nearest - start.z) / stepRay.z, t, next) : t;
                    fringe = start + stepRay * crossing;
                }
                return true;
            }
        } else {
            entering = true;
        }
        t = next + .015625 * dt;
        mip = min(mip + 1, lastMip);
    }
    return false;
}

bool urpTrace(Texture2D<float> pyramid, float3 origin, float3 delta, float thickness, uint budget, out float2 hit) {
    float3 unused;
    float2 slope;
    return urpTraceRay(pyramid, origin, delta, thickness, budget, false, hit, unused, slope);
}
#endif
