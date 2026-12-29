#include "world/world_pipeline.h"

#include "world/world_pipeline_registry.h"

namespace luciora {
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
