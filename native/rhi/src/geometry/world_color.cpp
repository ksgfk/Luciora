#include <luciora/geometry/world_color.h>

#include <cmath>

namespace luciora {
float DecodeWorldChannel(float encoded) noexcept {
    return encoded <= 0.04045f ? encoded / 12.92f : std::pow((encoded + 0.055f) / 1.055f, 2.4f);
}

void DecodeWorldRgb(float (&rgba)[4]) noexcept {
    for (unsigned i = 0; i < 3; ++i) rgba[i] = DecodeWorldChannel(rgba[i]);
}

uint32_t DecodeWorldArgb(uint32_t encoded) noexcept {
    uint32_t result = encoded & 0xff000000u;
    for (unsigned shift = 0; shift < 24; shift += 8) {
        const float channel = float((encoded >> shift) & 255u) / 255.f;
        result |= uint32_t(std::lround(255.f * DecodeWorldChannel(channel))) << shift;
    }
    return result;
}
}  // namespace luciora
