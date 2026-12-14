#pragma once

#include <luciora/pipeline/urp_history.h>
#include <luciora/pipeline/urp_visibility.h>

namespace luciora {
class UrpIndirect final {
public:
    UrpIndirect(SrpShaderLibrary& library, radray::gpu::Sampler* linear);
    bool Record(WorldDraws& draws, RasterPassPlan::Target& color, const RasterPassPlan::Target& depth, const RendererConfig& config,
                UrpVisibility& visibility);

private:
    SrpShaderLibrary& _library;
    radray::gpu::Sampler* _linear;
    std::optional<UrpHistory> _irradiance, _visibility, _radiance, _reflections;
};
}  // namespace luciora
