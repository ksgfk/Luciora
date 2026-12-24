#pragma once
#include <luciora/shader/xir_rhi_compiler.h>
namespace luciora::compiler {
struct OutputParameters {
    int32_t FlipHeight;
    int32_t LinearSource;
    int32_t Encoding;
    float PaperScale;
    int32_t SrcWidth;
    int32_t SrcHeight;
    int32_t DstWidth;
    int32_t DstHeight;
    float UiScale;
    uint32_t Pad[3];
};
static_assert(sizeof(OutputParameters) == 48);
void AddOutputShaders(std::vector<Builtin>& result, bool d3d);
}  // namespace luciora::compiler
