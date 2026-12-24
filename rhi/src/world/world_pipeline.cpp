#include <luciora/world/world_pipeline.h>

#include <luciora/world/modern_world_pipeline.h>
#include <luciora/world/vanilla_world_pipeline.h>

namespace luciora {
TranslucencyRequirements WorldPipeline::Translucency() const noexcept {
    return {};
}

radray::unique_ptr<WorldPipeline> WorldPipeline::Create(std::string_view id) {
    if (id == "luciora:passthrough") return radray::make_unique<LdrWorldPipeline>();
    if (id == "luciora:vanilla") return radray::make_unique<VanillaWorldPipeline>();
    if (id == "luciora:modern") return radray::make_unique<ModernWorldPipeline>();
    return {};
}

bool WorldPipeline::Configure(std::string_view json) {
    return json == "{}";
}

void WorldPipeline::OnActivate() noexcept {}

void WorldPipeline::OnDeactivate() noexcept {}
}  // namespace luciora
