#ifndef LUCIORA_URP_CELESTIAL_DISC
#define LUCIORA_URP_CELESTIAL_DISC
#include "common/per_view.hlsli"

// Apparent radii in the sky rendition, also used for the angular
// footprint of sunlight and moonlight passing through a water surface.
static const float3 URP_SOLAR_SPECTRUM = float3(18.1, 17.2, 16.6);
static const float URP_MOON_RADIUS = .048;

float urpSunRadius() {
    return .033 + .011 * LunarDusk.w;
}
#endif
