#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

#include <radray/types.h>
#include <radray/viewport.h>
#include <luciora/gpu.h>

namespace luciora::wire {
struct Pass {
    uint32_t Opcode{};
    uint32_t Size{};
    uint32_t Colors{};
    uint32_t Depth{};
    radray::Rect Area{};
};

struct Draw {
    uint32_t Opcode{};
    uint32_t Size{};
    luciora_gpu_pipeline* Pipeline{};
    uint32_t Kind{};
    uint32_t Count{};
    uint32_t Instances{};
    uint32_t First{};
    uint32_t FirstInstance{};
    int32_t Base{};
    radray::Rect Scissor{};
    uint32_t Bindings{};
    uint32_t Push{};
};

static_assert(sizeof(Pass) == 32 && sizeof(Draw) == 64);

bool ValidWireHeader(const Pass& header, size_t length) noexcept;

bool ValidWireHeader(const Draw& header, size_t length) noexcept;

template <class T>
bool ReadRasterHeader(std::span<const radray::byte> bytes, T& header) {
    if (bytes.size() < sizeof(T)) return false;
    std::memcpy(&header, bytes.data(), sizeof(T));
    return ValidWireHeader(header, bytes.size());
}
}  // namespace luciora::wire
