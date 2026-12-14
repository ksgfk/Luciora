#ifndef LUCIORA_URP_DOME
#define LUCIORA_URP_DOME
#include "urp/waves.hlsli"

// The port is concentric with the entrance pupil. Water in front of the
// port is integrated once, regardless of which side contains the eye.
static const float URP_PORT_RADIUS = .075;
static const float URP_CAPILLARY = .0027;  // sqrt(surface tension / (rho * g))

bool urpAtInterface() {
    return (ViewEffects & LC_LENS) && WorldMedium < 2 && abs(SurfaceY) < .18;
}

struct UrpPort {
    float3 normal;
    float elevation;
    float coverage;
};

UrpPort urpPort(float3 direction) {
    float3 dome = URP_PORT_RADIUS * direction;
    UrpWave wave = urpWaves(dome, false);
    UrpPort port;
    port.normal = normalize(float3(-wave.gradient.x, 1, -wave.gradient.y));
    port.elevation = (dome.y - SurfaceY - wave.displacement.y) * port.normal.y;
    const float pupil = .0015;
    port.coverage = 1 - smoothstep(-pupil, pupil, port.elevation);
    return port;
}
#endif
