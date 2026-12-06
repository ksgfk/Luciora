#ifndef LUCIORA_MC_LIGHTING_HLSLI
#define LUCIORA_MC_LIGHTING_HLSLI

float2 mcLightmapUV(int2 light) {
    return clamp(float2(light) / 256.0 + 0.5 / 16.0, 0.5 / 16.0, 15.5 / 16.0);
}

float linearFogValue(float distance, float start, float end) {
    if (distance <= start) return 0;
    if (distance >= end) return 1;
    return (distance - start) / (end - start);
}

#endif
