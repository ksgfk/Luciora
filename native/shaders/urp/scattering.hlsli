#ifndef LUCIORA_URP_SCATTERING
#define LUCIORA_URP_SCATTERING
#include "urp/celestial_disc.hlsli"

// Distances and inverse mean free paths in kilometres. The ozone profile is
// triangular between 10 and 40 km. Radiance travels in linear Rec.709.
static const float URP_GROUND = 6360;
static const float URP_TOP = URP_GROUND + 100;
static const float URP_INV_4PI = .07957747155;
struct UrpAir {
    float3 rayleigh;
    float mie;
    float3 extinction;
};

// Number-density profiles for Rayleigh, aerosols and ozone. Separate
// the profiles from their cross sections so path integrals are independent
// of the current camera, humidity, weather and light direction.
float3 urpAirDensity(float altitude) {
    float h = max(0, altitude);
    return float3(exp(-h / 8), exp(-h / 1.2), saturate(1 - abs(h - 25) / 15));
}

float urpTurbidity() {
    return 1 + 1.7 * Climate.y + .72 * Climate.x + 3 * Rainfall;
}

UrpAir urpAirCoefficients(float3 density, float turbidity) {
    UrpAir air;
    air.rayleigh = float3(.005802, .013558, .0331) * density.x;
    air.mie = .003996 * turbidity * density.y;
    air.extinction = air.rayleigh + air.mie / .9 + float3(.000650, .001881, .000085) * density.z;
    return air;
}

UrpAir urpAir(float altitude) {
    return urpAirCoefficients(urpAirDensity(altitude), urpTurbidity());
}

float urpHG(float mu, float g) {
    float k = max(.0001, 1 + g * g - 2 * g * mu);
    return (1 - g * g) * rsqrt(k) / k * URP_INV_4PI;
}

// Distance to the ground tangent squared. Factoring the difference
// of radii keeps sub-metre heights meaningful on a 6360 km planet.
float urpTangent2(float h) {
    return h * (2 * URP_GROUND + h);
}

float urpHeightFromTangent2(float rho2) {
    return rho2 / (URP_GROUND + sqrt(URP_GROUND * URP_GROUND + rho2));
}

float urpTopPath(float h, float mu) {
    float b = (URP_GROUND + h) * mu;
    float q = (100 - h) * (URP_TOP + URP_GROUND + h);
    float root = sqrt(max(0, b * b + q));
    return b <= 0 ? root - b : q / (root + b);
}

float urpAirPath(float h, float mu, out bool ground) {
    float b = (URP_GROUND + h) * mu;
    float rho2 = urpTangent2(h);
    float inner = b * b - rho2;
    ground = b < 0 && inner >= 0;
    return ground ? rho2 / max(1e-9, sqrt(max(0, inner)) - b) : urpTopPath(h, mu);
}

float urpRayHeight(float h, float mu, float s) {
    return urpHeightFromTangent2(max(0, urpTangent2(h) + s * (s + 2 * (URP_GROUND + h) * mu)));
}

// Bruneton's horizon-distance chart covers only unobstructed paths.
// The last column is a tangent, never a blend with an opaque planet.
static const float2 URP_TRANSMITTANCE_SIZE = float2(256, 64);

float2 urpBeamUv(float h, float mu) {
    float rho = sqrt(urpTangent2(h));
    float horizon = sqrt(urpTangent2(100));
    float zenith = 100 - h;
    float span = rho + horizon - zenith;
    float2 unit = float2((urpTopPath(h, mu) - zenith) / span, rho / horizon);
    return (.5 + saturate(unit) * (URP_TRANSMITTANCE_SIZE - 1)) / URP_TRANSMITTANCE_SIZE;
}

// Return the altitude, zenith cosine and distance represented by a texel.
float3 urpBeamPath(float2 pixel) {
    float2 unit = pixel / (URP_TRANSMITTANCE_SIZE - 1);
    float horizon = sqrt(urpTangent2(100));
    float rho = unit.y * horizon;
    float h = min(100, urpHeightFromTangent2(rho * rho));
    float d = lerp(100 - h, rho + horizon, unit.x);
    float residual = (100 - h) * (URP_TOP + URP_GROUND + h) - d * d;
    float mu = d > 0 ? residual / (2 * (URP_GROUND + h) * d) : 1;
    return float3(h, clamp(mu, -1, 1), d);
}

float3 urpColumnDensity(float3 path) {
    float3 density = 0;
    // Composite two-node Gaussian quadrature. Bias upward paths toward
    // the dense lower atmosphere. Tangent paths need samples on both legs.
    const uint intervals = 96;
    float begin = 0;
    [loop]
    for (uint i = 1; i <= intervals; ++i) {
        float u = i / float(intervals);
        float end = (path.y >= 0 ? u * u : u) * path.z;
        float halfStep = .5 * (end - begin);
        float middle = .5 * (end + begin);
        float offset = halfStep * rsqrt(3.0);
        float a = urpRayHeight(path.x, path.y, middle - offset);
        float b = urpRayHeight(path.x, path.y, middle + offset);
        density += halfStep * (urpAirDensity(a) + urpAirDensity(b));
        begin = end;
    }
    return density;
}

// Visible area and vertical centroid of a circular emitter clipped by
// the geometric horizon. Unit offsets are measured in apparent radii.
float2 urpSolarSegment(float x) {
    if (x <= -1) return 0;
    if (x >= 1) return float2(1, 0);
    float y = sqrt(1 - x * x);
    float area = acos(-x) + x * y;
    float moment = (2.0 / 3) * y * y * y;
    return float2(saturate(area / 3.14159265), saturate(moment / max(1e-7, area)));
}

float3 urpDiskBeam(Texture2D<float4> table, float height, float mu, float angularRadius) {
    float h = clamp(height, 0, 100);
    float r = URP_GROUND + h;
    float limb = -sqrt(urpTangent2(h)) / r;
    float radius = angularRadius * (URP_GROUND / r);
    float2 visible = urpSolarSegment((mu - limb) / radius);
    float2 uv = urpBeamUv(h, max(limb, mu + radius * visible.y));
    float3 column = table.SampleLevel(LinearClampSampler, uv, 0).rgb;
    return visible.x * exp(-urpAirCoefficients(column, urpTurbidity()).extinction);
}

float3 urpMeridian(float cosine) {
    return float3(sqrt(saturate(1 - cosine * cosine)), cosine, 0);
}

// Reserve eight times the linear angular resolution at the horizon.
// Both end points of each interval are stored at texel centres.
static const float2 URP_MULTIPLE_SIZE = float2(32, 32);
static const float URP_HORIZON_SLOPE = 1.0 / 8;

float urpMultiCosine(float x) {
    return x * lerp(URP_HORIZON_SLOPE, 1, abs(x));
}

float2 urpMultiUv(float height, float mu) {
    const float a = URP_HORIZON_SLOPE;
    float x = 2 * mu / (a + sqrt(a * a + 4 * (1 - a) * abs(mu)));
    float2 uv = saturate(float2(.5 + .5 * x, sqrt(max(0, height) / 100)));
    return (.5 + uv * (URP_MULTIPLE_SIZE - 1)) / URP_MULTIPLE_SIZE;
}

float3 urpSourceIntegral(float3 extinction, float stepLength) {
    float3 tau = extinction * stepLength;
    float3 series = 1 - tau * (.5 - tau / 6);
    float3 ratio = (1 - exp(-tau)) / max(tau, 1e-6);
    return stepLength * select(tau < .01, series, ratio);
}

float urpEyeAltitude() {
    return clamp((CameraBlock.y + CameraFraction.y - SeaLevel) * .001, .005, 99);
}
#endif
