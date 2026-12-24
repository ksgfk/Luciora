#pragma once
#include <luciora/shader/spirv_reflection.h>
#include <cstddef>
#include <functional>

namespace luciora::compiler {
struct Stage {
    Reflection Interface;
    std::vector<uint32_t> Spirv;
    std::vector<std::byte> Dxil;
};
struct Builtin {
    std::string Id, Mode;
    Stage Vertex, Pixel;
    std::string RenderState{"{}"};
};
using BuiltinRegistrar = void (*)(std::vector<Builtin>&, bool);
void RegisterPipelineShaders(std::vector<Builtin>& programs, bool d3d, std::span<const BuiltinRegistrar> registrars);
std::vector<Builtin> CompileBuiltins(bool d3d);
}  // namespace luciora::compiler
