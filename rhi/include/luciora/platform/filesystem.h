#pragma once

#include <cstdint>
#include <filesystem>

namespace luciora::platform {

[[nodiscard]] uint32_t CurrentProcessId() noexcept;
[[nodiscard]] bool AtomicReplaceFile(const std::filesystem::path& source, const std::filesystem::path& target);

}  // namespace luciora::platform
