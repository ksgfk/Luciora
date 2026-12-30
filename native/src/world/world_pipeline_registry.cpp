#include "world/world_pipeline_registry.h"

#include <array>

#include "world/titan_world_pipeline.h"
#include "world/vanilla_world_pipeline.h"

namespace luciora {
namespace {
constexpr uint32_t kTitanPreferredStreams =
    LUCIORA_GPU_EXTRACT_MATERIALS | LUCIORA_GPU_EXTRACT_PURE_VOXEL_AO |
    LUCIORA_GPU_EXTRACT_PBR_ATLASES | LUCIORA_GPU_EXTRACT_ENVIRONMENT |
    LUCIORA_GPU_EXTRACT_TEMPORAL_HISTORY | LUCIORA_GPU_EXTRACT_RESIDENT_360;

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
        false,
        false,
        0u},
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
        false,
        false,
        0u},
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
        true,
        true,
        kTitanMinColorAttachments},
};

// Startup contract invariants for the built-in world pipelines:
// - luciora:passthrough: LDR + Passthrough + NATIVE_RAW, zero extra stream/hardware requirements.
// - luciora:vanilla: LDR + VanillaOrdered + NATIVE_RAW, zero extra stream/hardware requirements.
// - luciora:titan: LinearHdrReactive + VanillaOrdered (classic ordered transparency) + TITAN_CLUSTER_SOA,
//   requiring DescriptorIndexing (bindless), IndirectDraw, IndirectFirstInstance, IndependentBlend,
//   and >= 5 color attachments at lock time.
static_assert(
    kBuiltInWorldPipelines[0].Id == "luciora:passthrough" &&
    kBuiltInWorldPipelines[0].Profile.struct_size == sizeof(luciora_gpu_extraction_profile) &&
    kBuiltInWorldPipelines[0].Profile.canvas_mode == LUCIORA_GPU_CANVAS_LDR &&
    kBuiltInWorldPipelines[0].Profile.transparency_model == LUCIORA_GPU_TRANSPARENCY_PASSTHROUGH &&
    kBuiltInWorldPipelines[0].Profile.terrain_layout == LUCIORA_GPU_TERRAIN_LAYOUT_NATIVE_RAW &&
    kBuiltInWorldPipelines[0].Profile.preferred_streams == LUCIORA_GPU_EXTRACT_NONE &&
    kBuiltInWorldPipelines[0].Profile.required_capabilities == 0u &&
    kBuiltInWorldPipelines[0].Profile.quad_stride_bytes == 0u &&
    kBuiltInWorldPipelines[0].Profile.reserved == 0u &&
    !kBuiltInWorldPipelines[0].RequiresBindless &&
    !kBuiltInWorldPipelines[0].RequiresIndirectFirstInstance &&
    !kBuiltInWorldPipelines[0].RequiresIndependentBlend &&
    kBuiltInWorldPipelines[0].MinColorAttachments == 0u);

static_assert(
    kBuiltInWorldPipelines[1].Id == "luciora:vanilla" &&
    kBuiltInWorldPipelines[1].Profile.struct_size == sizeof(luciora_gpu_extraction_profile) &&
    kBuiltInWorldPipelines[1].Profile.canvas_mode == LUCIORA_GPU_CANVAS_LDR &&
    kBuiltInWorldPipelines[1].Profile.transparency_model == LUCIORA_GPU_TRANSPARENCY_VANILLA_ORDERED &&
    kBuiltInWorldPipelines[1].Profile.terrain_layout == LUCIORA_GPU_TERRAIN_LAYOUT_NATIVE_RAW &&
    kBuiltInWorldPipelines[1].Profile.preferred_streams == LUCIORA_GPU_EXTRACT_NONE &&
    kBuiltInWorldPipelines[1].Profile.required_capabilities == 0u &&
    kBuiltInWorldPipelines[1].Profile.quad_stride_bytes == 0u &&
    kBuiltInWorldPipelines[1].Profile.reserved == 0u &&
    !kBuiltInWorldPipelines[1].RequiresBindless &&
    !kBuiltInWorldPipelines[1].RequiresIndirectFirstInstance &&
    !kBuiltInWorldPipelines[1].RequiresIndependentBlend &&
    kBuiltInWorldPipelines[1].MinColorAttachments == 0u);

static_assert(
    kBuiltInWorldPipelines[2].Id == "luciora:titan" &&
    kBuiltInWorldPipelines[2].Profile.struct_size == sizeof(luciora_gpu_extraction_profile) &&
    kBuiltInWorldPipelines[2].Profile.canvas_mode == LUCIORA_GPU_CANVAS_LINEAR_REACTIVE &&
    kBuiltInWorldPipelines[2].Profile.transparency_model == LUCIORA_GPU_TRANSPARENCY_VANILLA_ORDERED &&
    kBuiltInWorldPipelines[2].Profile.terrain_layout == LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA &&
    (kBuiltInWorldPipelines[2].Profile.preferred_streams & LUCIORA_GPU_EXTRACT_MATERIAL_LUT) == 0u &&
    kBuiltInWorldPipelines[2].Profile.preferred_streams == kTitanPreferredStreams &&
    kBuiltInWorldPipelines[2].Profile.required_capabilities == 0u &&
    kBuiltInWorldPipelines[2].Profile.quad_stride_bytes == 0u &&
    kBuiltInWorldPipelines[2].Profile.reserved == 0u &&
    kBuiltInWorldPipelines[2].RequiresBindless &&
    kBuiltInWorldPipelines[2].RequiresIndirectFirstInstance &&
    kBuiltInWorldPipelines[2].RequiresIndependentBlend &&
    kBuiltInWorldPipelines[2].MinColorAttachments == kTitanMinColorAttachments);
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
