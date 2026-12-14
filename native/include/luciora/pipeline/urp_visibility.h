#pragma once

#include <luciora/pipeline/world_renderer.h>

namespace luciora {
// Only the packed terrain pass writes these material channels. The radial distance
// stamp lets a later forward draw invalidate covered attributes without a depth copy.
struct UrpVisibility {
    radray::RDGTextureHandle Shading{}, BaseReflectance{}, Distance{}, Hierarchy{};
    radray::RDGTextureHandle Irradiance{}, Occlusion{}, Reflection{}, Water{}, Motion{}, Occluders{};

    static bool Supports(const lc_world_terrain* terrain);
    static std::optional<UrpVisibility> RecordTerrain(SrpShaderLibrary& library, WorldDraws& draws, RasterPassPlan::Target color, const RasterPassPlan::Target& depth, bool occlusion);
    struct Candidate {
        radray::gpu::DrawIndexedIndirectArguments Draw;
        int32_t Origin[3];
    };
    static_assert(sizeof(Candidate) == 32 && offsetof(Candidate, Origin) == 20);
    static bool Cull(SrpShaderLibrary& library, const SrpMaterialPass& program, radray::RDGBuilder& graph, radray::RDGBufferHandle view, radray::RDGTextureHandle depth,
                     std::span<const Candidate> draws, float extent, radray::RDGBufferHandle output);
    static radray::RDGTextureHandle ReduceDepth(SrpShaderLibrary& library, const SrpMaterialPass& program, radray::RDGBuilder& graph, radray::RDGTextureHandle depth, uint32_t divisor = 1, bool baseOnly = false);
};
}  // namespace luciora
