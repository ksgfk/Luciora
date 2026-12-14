#pragma once

#include <luciora/pipeline/urp_history.h>
#include <luciora/pipeline/world_renderer.h>

namespace luciora {
class UrpMedia final {
public:
    static bool Record(SrpShaderLibrary& library, WorldDraws& draws, radray::gpu::Sampler* linear, std::optional<UrpHistory>& history, radray::RDGTextureHandle occluders);
};
}  // namespace luciora
