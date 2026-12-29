#pragma once

#include <luciora/gpu.h>
#include <radray/types.h>

#include <span>
#include <string_view>

namespace luciora {
class WorldPipeline;

struct WorldPipelineDescriptor {
    std::string_view Id;
    luciora_gpu_extraction_profile Profile;
    radray::unique_ptr<WorldPipeline> (*Create)();
    bool RequiresBindless{false};
    bool RequiresIndirectFirstInstance{false};
};

[[nodiscard]] std::span<const WorldPipelineDescriptor> ListWorldPipelines() noexcept;
[[nodiscard]] const WorldPipelineDescriptor* FindWorldPipeline(std::string_view id) noexcept;
[[nodiscard]] radray::unique_ptr<WorldPipeline> CreateWorldPipeline(std::string_view id);
}  // namespace luciora
