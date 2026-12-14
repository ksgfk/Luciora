#ifndef LUCIORA_URP_COAT
#define LUCIORA_URP_COAT

// C is the directional albedo of the film. For each component of the
// substrate B, integrate the light returned toward the film, B[C].
// Use the same multiple-scatter and unfolded transmission as urpDirect.
struct UrpCoatReturn {
    float3 specular;
    float3 diffuse;
    float3 transmitted;
};

struct UrpCoatIntegral {
    float3 repeated;
    float3 pigment;
    float3 escape;
    float missed;
    float forward;
};

float3 urpWeightedSpecular(float3 f0, float3 repeated, float2 weighted, float lost) {
    return f0 * (weighted.x - weighted.y) + weighted.y + repeated * lost;
}

UrpCoatIntegral urpCoatIntegral(UrpSurface s, float4 view, float4 weighted, float4 moment) {
    UrpCoatIntegral layer;
    layer.repeated = urpRepeatedFresnel(s.f0, view.z);
    layer.pigment = (1 - s.metal) * s.albedo;
    layer.missed = moment.w;
    float3 specular = urpEnvironmentResponse(s.f0, view.zwzw);
    float3 returned = urpWeightedSpecular(s.f0, layer.repeated, weighted.zw, layer.missed * (1 - view.z));
    layer.escape = saturate((moment.z - returned) / max(1e-5, 1 - specular));
    float alpha = s.roughness * s.roughness;
    layer.forward = alpha * alpha / (.25 + alpha * alpha);
    return layer;
}

// With weight=1 this evaluates the return along one direction. With
// weight=<C> and the doubly weighted moments it evaluates <C, B[C]>.
UrpCoatReturn urpCoatReturn(UrpSurface s, UrpCoatIntegral layer, float weight, float2 e, float2 filtered) {
    float3 reflected = urpWeightedSpecular(s.f0, layer.repeated, e, weight - e.x);
    float lost = layer.missed * (weight - e.x);
    float3 escape = layer.escape * max(0, weight - reflected);
    float3 forward = (1 - s.f0) * (filtered.x - filtered.y) + (1 - layer.repeated) * lost;
    UrpCoatReturn paths;
    paths.specular = urpWeightedSpecular(s.f0, layer.repeated, filtered, lost);
    paths.diffuse = layer.pigment * (1 - s.transmission) * escape;
    paths.transmitted = layer.pigment * s.transmission * lerp(escape, forward, layer.forward);
    return paths;
}

float3 urpBothSides(UrpCoatReturn paths) {
    return paths.specular + paths.diffuse + paths.transmitted;
}

// Keep the first return directional. For subsequent bounces approximate
// internal reflection by the reciprocal kernel C(v) C(l) / <C>. The sum
// and difference of the two faces each form an independent geometric series.
float3 urpCoatBounces(UrpSurface s, float4 view, float4 light, float nv, float nl, bool back) {
    float4 wv = urpWeightedEnergy(nv, s.roughness);
    float4 wl = urpWeightedEnergy(nl, s.roughness);
    float4 moment = urpEnergyColumn(128, s.roughness);
    UrpCoatIntegral layer = urpCoatIntegral(s, view, wv, moment);
    UrpCoatReturn v = urpCoatReturn(s, layer, 1, view.xy, wv.xy);
    UrpCoatReturn l = urpCoatReturn(s, layer, 1, light.xy, wl.xy);
    UrpCoatReturn m = urpCoatReturn(s, layer, moment.z, wv.zw, moment.xy);
    float3 sumV = urpBothSides(v);
    float3 sumL = urpBothSides(l);
    float3 gap = max(1e-5, moment.z - urpBothSides(m));
    float3 even = sumV * sumL / gap;
    if (s.transmission <= 0) return even;
    float3 odd = (sumV - 2 * v.transmitted) * (sumL - 2 * l.transmitted) / (gap + 2 * m.transmitted);
    return .5 * (even + (back ? -odd : odd));
}
#endif
