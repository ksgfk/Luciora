#ifndef LUCIORA_URP_SKY_CHART
#define LUCIORA_URP_SKY_CHART

// Full azimuth retains both sides of the solar meridian. The cosine
// warp concentrates angular samples around the sun and its antipode.
float2 urpSkyAzimuth(float u, float2 sun) {
    float x = 2 * u - 1;
    float angle = sign(x) * 1.57079633 * (1 - cos(3.14159265 * x));
    return sun * cos(angle) + float2(-sun.y, sun.x) * sin(angle);
}

float urpSkyLongitude(float2 ray, float2 sun) {
    if (dot(ray, ray) < 1e-16) return .5;
    float s = dot(ray, float2(-sun.y, sun.x));
    float angle = abs(atan2(s, dot(ray, sun)));
    return .5 + (s < 0 ? -1 : 1) * asin(sqrt(saturate(angle / 3.14159265))) / 3.14159265;
}

// The last column stores spectral transmission and the horizon cosine.
// Clamp azimuth to texel centres so neither side of the meridian can
// filter across this boundary. Elevation is shared by both charts.
float2 urpSkyRow(float elevation, uint2 size) {
    float v = .5 + .5 * sign(elevation) * sqrt(abs(elevation));
    return (float2(size.x - .5, .5 + saturate(v) * (size.y - 1))) / size;
}

float2 urpSkyUv(float u, float elevation, uint2 size) {
    return float2((.5 + saturate(u) * (size.x - 2)) / size.x, urpSkyRow(elevation, size).y);
}

#endif
