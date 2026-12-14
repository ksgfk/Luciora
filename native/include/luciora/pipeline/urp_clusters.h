#pragma once

#include <luciora/pipeline/world_renderer.h>

namespace luciora {
struct UrpClusters {
    uint32_t Width, Height, WordsPerCell;
    uint64_t Bytes;

    // Resolve an LC emitter to a single linear-RGB sample shared by every receiver.
    static lc_world_light SampleLight(lc_world_light source, float seconds) noexcept;
    static UrpClusters Layout(uint32_t width, uint32_t height, uint32_t lights);
    static UrpClusters Upload(WorldDraws& draws, bool secondary);
    static radray::RDGBufferHandle UploadVolume(radray::RDGBuilder& graph, const lc_world_volume& volume, const lc_water_section* water, const uint32_t* detail);
    bool Record(SrpShaderLibrary& library, WorldDraws& draws) const;
    static bool Build(SrpShaderLibrary& library, const MaterialArchetype& material, radray::RDGBuilder& graph, radray::RDGBufferHandle view, radray::RDGBufferHandle lights,
                      radray::RDGBufferHandle grid, uint32_t count, uint64_t bytes);
};
}  // namespace luciora
