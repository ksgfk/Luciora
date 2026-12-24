#pragma once
#include <luciora/shader/xir_rhi_compiler.h>
namespace luciora::compiler {
struct ModernResolveParams {
    float ExposureScale;
    uint32_t TonemapMode;
    uint32_t DebugView;
    uint32_t HasEnv;
    float SunDir[3];
    float RainLevel;
    float SkyColor[3];
    uint32_t Pad;
};
static_assert(sizeof(ModernResolveParams) == 48);
void AddModernPipelineShaders(std::vector<Builtin>& result, bool d3d);
}  // namespace luciora::compiler
