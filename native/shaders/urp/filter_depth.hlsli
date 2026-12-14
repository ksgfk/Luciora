#ifndef LUCIORA_FILTER_DEPTH
#define LUCIORA_FILTER_DEPTH

// Extinction in a closed block is assigned to the midpoint of its light
// chord. Entry and exit fragments of that block then have the same support.
float urpChordOffset(float3 position, float3 light) {
    float3 p = lerp(1 - position, position, step(0, light));
    p = lerp(.5, p, step(1e-6, abs(light)));
    float3 stride = rcp(max(abs(light), 1e-6));
    float3 backward = p * stride, forward = (1 - p) * stride;
    float lo = min(backward.x, min(backward.y, backward.z));
    float hi = min(forward.x, min(forward.y, forward.z));
    return .5 * (hi - lo);
}

struct OpticalMoments {
    float4 total : SV_Target0;
    float4 moment : SV_Target1;
};

OpticalMoments urpFilterMoments(float3 extinction, float distance) {
    OpticalMoments output;
    output.total = float4(extinction, distance);
    output.moment = float4(extinction * distance, -distance);
    return output;
}

// Each channel stores the zeroth and first moments of optical depth.
// Alpha stores the two extreme depths (larger d is closer to the sun).
// For a receiver between the extremes, solve for the amount of attenuation
// on the near layer. This is exact for two supports. Denser stacks preserve
// total energy and spectral centroid, with no negative optical depth.
float3 urpOpticalDepth(float4 total, float4 moment, float receiver) {
    if (receiver >= total.w) return 0;
    if (receiver < -moment.w) return total.rgb;
    float width = max(total.w + moment.w, 1e-5);
    return clamp((moment.rgb + moment.w * total.rgb) / width, 0, total.rgb);
}
#endif
