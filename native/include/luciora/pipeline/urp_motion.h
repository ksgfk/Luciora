#pragma once

#include <luciora/pipeline/world_renderer.h>

namespace luciora {
// XY is previous minus current unjittered UV, Z previous radial distance,
// W surface reactivity. Coverage from translucency is resolved after OIT.
class UrpMotion final {
public:
    static void Upload(WorldDraws& draws);
    static radray::RDGTextureHandle Record(SrpShaderLibrary& library, WorldDraws& draws, const RasterPassPlan::Target& color,
                                           const RasterPassPlan::Target& depth, radray::RDGTextureHandle distance, const TemporalReprojection& settings);
};
}  // namespace luciora
