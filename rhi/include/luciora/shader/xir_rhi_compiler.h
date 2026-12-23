#pragma once
#include <luciora/shader/spirv_reflection.h>
#include <cstddef>

namespace luciora::compiler {
struct Stage {
    Reflection Interface;
    std::vector<uint32_t> Spirv;
    std::vector<std::byte> Dxil;
};
struct Builtin {
    std::string Id, Mode;
    Stage Vertex, Pixel;
};
std::vector<Builtin> CompileBuiltins(bool d3d);
}  // namespace luciora::compiler
