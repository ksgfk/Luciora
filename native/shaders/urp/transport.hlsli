#ifndef LUCIORA_URP_TRANSPORT
#define LUCIORA_URP_TRANSPORT

// Radiance at the eye is S + T * L. Keeping the two terms separate allows
// refraction, reflection and extra direct lights to share one camera segment.
struct UrpTransport {
    float3 S;
    float3 T;
};

// A screen hit is already in camera units. Remove the in-scatter on
// the shared path, leaving T * L. Never divide by a near-zero transmittance.
float3 urpThroughInterface(UrpTransport path, float3 sampleRadiance) {
    return max(0, sampleRadiance - path.S);
}

#endif
