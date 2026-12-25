#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace luciora {

[[nodiscard]] std::array<uint8_t, 32> Sha256(std::span<const std::byte> bytes) noexcept;

}  // namespace luciora
