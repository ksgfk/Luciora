#include "world/vanilla_world_pipeline.h"

namespace luciora {
CanvasMode LdrWorldPipeline::Mode() const noexcept {
    return CanvasMode::LdrPassthrough;
}

bool LdrWorldPipeline::SetupGraph(WorldGraph& graph, const CompiledWorldFrame& frame) {
    for (const auto& node : frame.Nodes) {
        if (node.Terrain && !frame.Scene->SetupGraph(graph.Graph, graph.Imports, *node.Terrain)) return false;
    }
    for (uint32_t layer = 0u; layer < LUCIORA_LAYER_COUNT; ++layer) {
        if ((frame.SynthesizedTerrainMask & (1u << layer)) != 0u && frame.Terrain[layer] &&
            !frame.Scene->SetupGraph(graph.Graph, graph.Imports, *frame.Terrain[layer])) {
            return false;
        }
    }
    return !frame.HasClaimableCanvas() && graph.Emit(frame.Begin, frame.End);
}

TranslucencyRequirements VanillaWorldPipeline::Translucency() const noexcept {
    return {TransparencyModel::VanillaOrdered};
}
}  // namespace luciora
