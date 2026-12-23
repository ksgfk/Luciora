#include <luciora/geometry/quad_indices.h>

#include <cstring>

namespace luciora {
bool WriteQuadIndices(std::span<std::byte> destination, uint32_t quadCount) noexcept {
    if (quadCount > UINT32_MAX / 6u || destination.size() != kQuadIndexBytes * quadCount) return false;
    for (uint32_t q = 0; q < quadCount; ++q) {
        const uint32_t v = q * 4;
        const uint32_t indices[]{v, v + 1, v + 2, v + 2, v + 3, v};
        std::memcpy(destination.data() + q * sizeof(indices), indices, sizeof(indices));
    }
    return true;
}
}  // namespace luciora
