#ifndef __spirv__
float4 mcTerrainMultiply(float4x4 columns, float4 position) {
    precise float4 result = mad(columns[0], position.x, columns[1] * position.y);
    result = mad(columns[2], position.z, result);
    return mad(columns[3], position.w, result);
}
#endif
