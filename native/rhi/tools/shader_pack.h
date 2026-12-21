#pragma once

#include <luciora/platform.h>
#include <span>

namespace luciora {
// The argument range includes the executable name.
int RunShaderPack(std::span<char* const> argv);
}  // namespace luciora
