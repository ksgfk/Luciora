#pragma once
#include <luciora/world/world_pipeline.h>

namespace luciora {
class LdrWorldPipeline : public WorldPipeline {
public:
    CanvasMode Mode() const noexcept override;
    bool SetupGraph(WorldGraph& graph, const CompiledWorldFrame& frame) override;
};

class VanillaWorldPipeline final : public LdrWorldPipeline {
public:
    TranslucencyRequirements Translucency() const noexcept override;
};
}  // namespace luciora
