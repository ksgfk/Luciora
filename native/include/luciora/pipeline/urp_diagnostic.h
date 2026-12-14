#pragma once

#include <luciora/pipeline/urp_visibility.h>

namespace luciora {
class UrpDiagnostic final {
public:
    static bool Motion(UrpDebugView mode);
    static bool OpaqueDepth(UrpDebugView mode);
    static bool Water(WorldDraws& draws, const RasterPassPlan::Target& depth, UrpVisibility& visibility);
    static bool Record(SrpShaderLibrary& library, WorldDraws& draws, RasterPassPlan::Target& color, radray::RDGTextureHandle composite,
                       radray::RDGTextureHandle depth, const UrpVisibility& visibility, UrpDebugView mode);
};
}  // namespace luciora
