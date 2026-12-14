#pragma once

#include <optional>
#include <radray/runtime/gpu_resource.h>
#include <luciora/graph/world_view_globals.h>

namespace luciora {
class WorldDraws;

// Motion inspection needs the prior camera and weather without a pair of colour images.
struct UrpViewHistory {
    lc_world_state View{};
    uint32_t Frame{};

    TemporalReprojection Reproject(const WorldDraws& draws) const;
    void Remember(const WorldDraws& draws);
};

// Owning imports keep previously submitted images alive across resize and renderer retirement.
struct UrpHistory : UrpViewHistory {
    radray::array<radray::IntrusivePtr<radray::GpuTexture>, 2> Images;
    uint32_t Read{};

    static std::optional<UrpHistory> Create(radray::gpu::Device& device, uint32_t width, uint32_t height, uint32_t depth = 1);
    static bool Ensure(std::optional<UrpHistory>& history, WorldDraws& draws, uint32_t width, uint32_t height, uint32_t depth = 1);
    void Commit(WorldDraws& draws, radray::RDGTextureHandle output);
};
}  // namespace luciora
