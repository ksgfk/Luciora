#include "world/world_pipeline.h"

#include "world/world_pipeline_registry.h"

namespace luciora {
bool IsCrumblingOverlayNode(const WorldNode& node) noexcept {
    if (!node.ClaimedCanvas || node.Semantic != SemanticKind::CrumblingOverlay || !node.Draw) {
        return false;
    }
    const auto* state = node.Draw->PipelineState();
    return state != nullptr && state->Colors.size() == 2u && state->Depth.has_value() &&
           state->Depth->DepthTestEnable && !state->Depth->DepthWriteEnable &&
           !state->Depth->Stencil.has_value();
}

bool CompiledWorldFrame::UsesImprovedTransparency() const noexcept {
    return HasWorldTiledPass || (Scene != nullptr && Scene->View().use_improved_transparency != 0u);
}

TranslucencyRequirements WorldPipeline::Translucency() const noexcept {
    return {};
}

radray::unique_ptr<WorldPipeline> WorldPipeline::Create(std::string_view id) {
    return CreateWorldPipeline(id);
}

bool WorldPipeline::Configure(std::string_view json) {
    return json == "{}";
}

void WorldPipeline::OnActivate() noexcept {}

void WorldPipeline::OnDeactivate() noexcept {}

void WorldPipeline::CommitFrameState() noexcept {}

void WorldPipeline::RollbackFrameState() noexcept {}
}  // namespace luciora
