#pragma once

#include <functional>

namespace raynium::platform {
// Runs the compiler synchronously while preserving the host's signal handlers.
bool RunShaderCompilation(const std::function<bool()>& compile);
}  // namespace raynium::platform
