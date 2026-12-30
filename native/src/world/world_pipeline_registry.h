#pragma once

#include <luciora/gpu.h>
#include <radray/types.h>

#include <span>
#include <string_view>

namespace luciora {
class WorldPipeline;

// Titan deferred rigid G-buffer pass writes 5 simultaneous color targets (GBufferA/B/C, Velocity, Reactive).
inline constexpr uint32_t kTitanMinColorAttachments = 5u;

struct WorldPipelineDescriptor {
    std::string_view Id;
    luciora_gpu_extraction_profile Profile;
    radray::unique_ptr<WorldPipeline> (*Create)();
    bool RequiresBindless{false};
    bool RequiresIndirectFirstInstance{false};
    bool RequiresIndependentBlend{false};
    uint32_t MinColorAttachments{0u};
};

[[nodiscard]] std::span<const WorldPipelineDescriptor> ListWorldPipelines() noexcept;
[[nodiscard]] const WorldPipelineDescriptor* FindWorldPipeline(std::string_view id) noexcept;
[[nodiscard]] radray::unique_ptr<WorldPipeline> CreateWorldPipeline(std::string_view id);
}  // namespace luciora
