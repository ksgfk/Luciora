#pragma once
#include <cstddef>
#include <luciora/shader/spirv_reflection.h>

namespace luciora::compiler {
std::vector<std::byte> TranslateDxil(Words words);
bool ValidateDxil(std::span<const std::byte> code);
}  // namespace luciora::compiler
