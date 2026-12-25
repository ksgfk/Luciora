#pragma once
#include <cstddef>
#include <luciora/shader/spirv_reflection.h>

namespace luciora::compiler {
LUCIORA_LUISA_ADAPTER_API std::vector<std::byte> TranslateDxil(Words words);
LUCIORA_LUISA_ADAPTER_API bool ValidateDxil(std::span<const std::byte> code);
}  // namespace luciora::compiler
