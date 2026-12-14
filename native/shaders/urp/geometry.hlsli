#ifndef LUCIORA_URP_GEOMETRY
#define LUCIORA_URP_GEOMETRY

float2 urpFoldOct(float2 v) {
    return (1 - abs(v.yx)) * float2(v.x >= 0 ? 1 : -1, v.y >= 0 ? 1 : -1);
}

float2 urpEncodeNormal(float3 n) {
    n /= max(dot(abs(n), 1), 1e-7);
    return .5 + .5 * (n.z < 0 ? urpFoldOct(n.xy) : n.xy);
}

float3 urpDecodeNormal(float2 oct) {
    float2 v = oct * 2 - 1;
    float3 n = float3(v, 1 - dot(abs(v), 1));
    if (n.z < 0) n.xy = urpFoldOct(n.xy);
    return normalize(n);
}
// A symmetric 255-point grid gives the six axis-aligned cube normals
// exact representations in RG8_UNORM, including zero slope on each axis.
float2 urpStoreNormal(float3 n) {
    return urpEncodeNormal(n) * (254.0 / 255);
}

float3 urpLoadNormal(float2 encoded) {
    return urpDecodeNormal(round(encoded * 255) * (1.0 / 254));
}
#endif
