#pragma once

#include "world/world_pipeline.h"

#include <span>
#include <vector>

namespace luciora {

struct TitanGBufferTargets {
    radray::RDGTextureHandle GBufferA{};
    radray::RDGTextureHandle GBufferB{};
    radray::RDGTextureHandle GBufferC{};
    radray::RDGTextureHandle Velocity{};
    radray::RDGTextureHandle Reactive{};
    radray::RDGTextureHandle MainDepth{};
    radray::RDGBufferHandle Materials{};
    uint32_t MaterialCount{1u};
    radray::RDGTextureHandle FallbackWhite{};
};

[[nodiscard]] bool IsReplaceableRigidNode(const WorldNode& node) noexcept;

[[nodiscard]] bool AddTitanRigidGBufferPass(
    WorldGraph& graph,
    const CompiledWorldFrame& frame,
    std::span<const WorldNode> opaqueNodes,
    const TitanGBufferTargets& targets,
    radray::Rect area,
    std::pmr::vector<bool>& outHandledFlags);

}  // namespace luciora
