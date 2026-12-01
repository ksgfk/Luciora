#pragma once

#include <filesystem>
#include <optional>
#include <string_view>

namespace raynium::platform {
std::optional<std::filesystem::path> AbsoluteUtf8Path(std::string_view text);
}  // namespace raynium::platform
