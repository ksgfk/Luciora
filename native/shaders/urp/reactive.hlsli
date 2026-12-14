#ifndef LUCIORA_URP_REACTIVE
#define LUCIORA_URP_REACTIVE
// Compress linear HDR energy before accumulating. Clipping in YCoCg keeps a bright animated texel from tinting its neighbours.
float3 urpEncodeTemporal(float3 rgb) {
    rgb = max(0, rgb);
    float y = dot(rgb, float3(.25, .5, .25));
    return float3(y, .5 * (rgb.r - rgb.b), rgb.g - y) / (1 + y);
}

float urpTranslucency(float3 opaque, float3 composite) {
    return smoothstep(.006, .13, length(urpEncodeTemporal(opaque) - urpEncodeTemporal(composite)));
}
#endif
