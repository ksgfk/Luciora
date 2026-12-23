#pragma once
#include <luciora/shader/xir_rhi_compiler.h>
namespace luciora::compiler {
struct TerrainParameters {
    float Projection[16], Rotation[16];
    int32_t Camera[3];
    float Cutoff;
    float Fraction[3];
    uint32_t ExtendedColor;
    float Color[4], Fog[4], Pixel[2];
    uint32_t Features, UseRgss;
};
static_assert(sizeof(TerrainParameters) == 208);
void AddTerrainShaders(std::vector<Builtin>& result, bool d3d);
}  // namespace luciora::compiler
