#pragma once
#include <luciora/shader/xir_rhi_compiler.h>
#include <array>

namespace luciora::compiler {
// Each group owns four disjoint bins. All addresses and strides are bytes.
struct CullItem {
    float Min[3];
    uint32_t Counter;
    float Max[3];
    uint32_t Arguments;
    uint32_t Quads[7], BinStride;
};
struct CullView {
    std::array<std::array<float, 4>, 6> Planes;
    uint32_t Count, Padding[3];
};
static_assert(sizeof(CullItem) == 64 && sizeof(CullView) == 112);
Stage CompileWorldCull(bool d3d);
}  // namespace luciora::compiler
