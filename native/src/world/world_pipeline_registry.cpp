#include "world/world_pipeline_registry.h"

#include <array>

#include "world/titan_world_pipeline.h"
#include "world/vanilla_world_pipeline.h"

namespace luciora {
namespace {
constexpr uint32_t kTitanPreferredStreams =
    LUCIORA_GPU_EXTRACT_MATERIALS | LUCIORA_GPU_EXTRACT_PURE_VOXEL_AO |
    LUCIORA_GPU_EXTRACT_PBR_ATLASES | LUCIORA_GPU_EXTRACT_MATERIAL_LUT |
    LUCIORA_GPU_EXTRACT_ENVIRONMENT | LUCIORA_GPU_EXTRACT_TEMPORAL_HISTORY |
    LUCIORA_GPU_EXTRACT_RESIDENT_360;

radray::unique_ptr<WorldPipeline> CreatePassthrough() {
    return radray::make_unique<LdrWorldPipeline>();
}

radray::unique_ptr<WorldPipeline> CreateVanilla() {
    return radray::make_unique<VanillaWorldPipeline>();
}

radray::unique_ptr<WorldPipeline> CreateTitan() {
    return radray::make_unique<TitanWorldPipeline>();
}

constexpr std::array<WorldPipelineDescriptor, 3> kBuiltInWorldPipelines{
    WorldPipelineDescriptor{
        "luciora:passthrough",
        {sizeof(luciora_gpu_extraction_profile),
         LUCIORA_GPU_CANVAS_LDR,
         LUCIORA_GPU_TRANSPARENCY_PASSTHROUGH,
         LUCIORA_GPU_TERRAIN_LAYOUT_NATIVE_RAW,
         LUCIORA_GPU_EXTRACT_NONE,
         0u,
         0u,
         0u},
        &CreatePassthrough,
        false,
        false},
    WorldPipelineDescriptor{
        "luciora:vanilla",
        {sizeof(luciora_gpu_extraction_profile),
         LUCIORA_GPU_CANVAS_LDR,
         LUCIORA_GPU_TRANSPARENCY_VANILLA_ORDERED,
         LUCIORA_GPU_TERRAIN_LAYOUT_NATIVE_RAW,
         LUCIORA_GPU_EXTRACT_NONE,
         0u,
         0u,
         0u},
        &CreateVanilla,
        false,
        false},
    WorldPipelineDescriptor{
        "luciora:titan",
        {sizeof(luciora_gpu_extraction_profile),
         LUCIORA_GPU_CANVAS_LINEAR_REACTIVE,
         LUCIORA_GPU_TRANSPARENCY_VANILLA_ORDERED,
         LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA,
         kTitanPreferredStreams,
         0u,
         0u,
         0u},
        &CreateTitan,
        true,
        true},
};
}  // namespace

std::span<const WorldPipelineDescriptor> ListWorldPipelines() noexcept {
    return kBuiltInWorldPipelines;
}

const WorldPipelineDescriptor* FindWorldPipeline(std::string_view id) noexcept {
    for (const auto& entry : kBuiltInWorldPipelines) {
        if (entry.Id == id) return &entry;
    }
    return nullptr;
}

radray::unique_ptr<WorldPipeline> CreateWorldPipeline(std::string_view id) {
    const auto* entry = FindWorldPipeline(id);
    return entry && entry->Create ? entry->Create() : radray::unique_ptr<WorldPipeline>{};
}
}  // namespace luciora
