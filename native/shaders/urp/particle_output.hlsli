#ifndef LUCIORA_URP_PARTICLE_OUTPUT
#define LUCIORA_URP_PARTICLE_OUTPUT
#include "urp/reactive.hlsli"

struct UrpParticleOutput {
    float4 color : SV_Target0;
#ifdef LC_MOTION
    float4 opaque : SV_Target1;
    float4 motion : SV_Target2;
#endif
};

UrpParticleOutput urpParticle(float4 value) {
    UrpParticleOutput result;
    result.color = value;
#ifdef LC_MOTION
    // Refraction sees the same particles as the eye. Preserve the
    // snapshot distance and MAX only the reactive component of motion.
    result.opaque = value;
    result.motion = float4(0, 0, 0, max(value.a, urpTranslucency(0, value.rgb)));
#endif
    return result;
}
#endif
