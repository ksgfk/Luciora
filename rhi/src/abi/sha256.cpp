#include <luciora/abi/sha256.h>

#include <algorithm>
#include <bit>

namespace luciora {

std::array<uint8_t, 32> Sha256(std::span<const std::byte> bytes) noexcept {
    constexpr std::array<uint32_t, 64> kRoundConstants{
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};
    std::array<uint32_t, 8> hash{
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    const auto compress = [&](const std::byte* block) noexcept {
        std::array<uint32_t, 64> w{};
        for (size_t i = 0; i < 16u; ++i) {
            w[i] = (std::to_integer<uint32_t>(block[4u * i]) << 24u) |
                   (std::to_integer<uint32_t>(block[4u * i + 1u]) << 16u) |
                   (std::to_integer<uint32_t>(block[4u * i + 2u]) << 8u) |
                   std::to_integer<uint32_t>(block[4u * i + 3u]);
        }
        for (size_t i = 16u; i < 64u; ++i) {
            const uint32_t x = w[i - 15u];
            const uint32_t y = w[i - 2u];
            w[i] = w[i - 16u] + (std::rotr(x, 7) ^ std::rotr(x, 18) ^ (x >> 3u)) +
                   w[i - 7u] + (std::rotr(y, 17) ^ std::rotr(y, 19) ^ (y >> 10u));
        }
        auto [a, b, c, d, e, f, g, h] = hash;
        for (size_t i = 0; i < 64u; ++i) {
            const uint32_t t = h + (std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25)) +
                               ((e & f) ^ (~e & g)) + kRoundConstants[i] + w[i];
            const uint32_t u = (std::rotr(a, 2) ^ std::rotr(a, 13) ^ std::rotr(a, 22)) +
                               ((a & b) ^ (a & c) ^ (b & c));
            h = g;
            g = f;
            f = e;
            e = d + t;
            d = c;
            c = b;
            b = a;
            a = t + u;
        }
        const std::array<uint32_t, 8> delta{a, b, c, d, e, f, g, h};
        for (size_t i = 0; i < 8u; ++i) {
            hash[i] += delta[i];
        }
    };
    const uint64_t bitCount = static_cast<uint64_t>(bytes.size()) * 8ull;
    while (bytes.size() >= 64u) {
        compress(bytes.data());
        bytes = bytes.subspan(64u);
    }
    std::array<std::byte, 128> tail{};
    std::copy(bytes.begin(), bytes.end(), tail.begin());
    tail[bytes.size()] = std::byte{0x80};
    const size_t total = bytes.size() < 56u ? 64u : 128u;
    for (size_t i = 0; i < 8u; ++i) {
        tail[total - 1u - i] = static_cast<std::byte>((bitCount >> (8u * i)) & 0xffu);
    }
    compress(tail.data());
    if (total > 64u) {
        compress(tail.data() + 64u);
    }
    std::array<uint8_t, 32> digest{};
    for (size_t i = 0; i < 8u; ++i) {
        digest[4u * i] = static_cast<uint8_t>((hash[i] >> 24u) & 0xffu);
        digest[4u * i + 1u] = static_cast<uint8_t>((hash[i] >> 16u) & 0xffu);
        digest[4u * i + 2u] = static_cast<uint8_t>((hash[i] >> 8u) & 0xffu);
        digest[4u * i + 3u] = static_cast<uint8_t>(hash[i] & 0xffu);
    }
    return digest;
}

}  // namespace luciora
