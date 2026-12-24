#include <luciora/world/vanilla_world_pipeline.h>

namespace luciora {
CanvasMode LdrWorldPipeline::Mode() const noexcept {
    return CanvasMode::LdrPassthrough;
}

bool LdrWorldPipeline::SetupGraph(WorldGraph& graph, const CompiledWorldFrame& frame) {
    for (auto* layer : frame.Terrain) {
        if (layer && !frame.Scene->SetupGraph(graph.Graph, *layer)) return false;
    }
    return !frame.HasClaimableCanvas() && graph.Emit(frame.Begin, frame.End);
}

TranslucencyRequirements VanillaWorldPipeline::Translucency() const noexcept {
    return {TransparencyModel::VanillaOrdered, true, false};
}
}  // namespace luciora
