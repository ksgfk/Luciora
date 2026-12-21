#pragma once

#include <cstdint>

namespace luciora {
float DecodeWorldChannel(float encoded) noexcept;
void DecodeWorldRgb(float (&rgba)[4]) noexcept;
uint32_t DecodeWorldArgb(uint32_t encoded) noexcept;
}  // namespace luciora
