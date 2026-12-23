#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace luciora {
inline constexpr uint64_t kQuadIndexBytes = 6 * sizeof(uint32_t);

// Each quad uses four consecutive vertices and two triangles, starting at vertex zero.
bool WriteQuadIndices(std::span<std::byte> destination, uint32_t quadCount) noexcept;
}  // namespace luciora
