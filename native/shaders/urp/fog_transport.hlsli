#ifndef LUCIORA_URP_FOG_TRANSPORT
#define LUCIORA_URP_FOG_TRANSPORT

// Water already attenuates surfaces at full resolution. Its extinction
// also weights the radiance arriving from each froxel, but must never be
// written a second time to the scalar transmittance of the atmosphere.
struct UrpFogPath {
    float3 source;
    float3 throughput;
    float air;
};

float3 urpFogIntegral(float3 tau, float3 t) {
    // The integral of exp(-tau*x) over [0,1]. A short interval may
    // round t to one even though a source in the interval is visible.
    float3 quotient = (1 - t) / max(1e-6, tau);
    float3 x = min(.002, tau);
    float3 series = 1 - x * (.5 - x / 6);
    return lerp(series, quotient, step(.002, tau));
}

void urpFogInterval(inout UrpFogPath path, float4 field, float distance, float3 liquid) {
    float air = max(0, field.a * distance);
    float3 tau = air + liquid;
    float3 t = exp(-tau);
    path.source += path.throughput * field.rgb * (distance * urpFogIntegral(tau, t));
    path.throughput *= t;
    path.air *= exp(-air);
}

// Ratio of absorbed fractions as extinction is scaled. The limiting
// value for a transparent interval follows from L'Hopital's rule.
float urpFogEnergy(float t, float scaled, float strength) {
    return t < .9999 ? (1 - scaled) / (1 - t) : strength;
}
#endif
