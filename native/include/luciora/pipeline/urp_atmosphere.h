#pragma once

#include <radray/runtime/gpu_resource.h>
#include <luciora/pipeline/world_renderer.h>

namespace luciora {
class UrpAtmosphere final {
public:
    static constexpr uint32_t kProbeLevels = 6;
    static bool Prefilter(SrpShaderLibrary& library, const SrpMaterialPass& program, radray::RDGBuilder& graph,
                          radray::RDGTextureHandle probe, radray::RDGBufferHandle view, radray::gpu::Sampler* linear);
    static bool Record(SrpShaderLibrary& library, WorldDraws& draws, radray::gpu::Sampler* linear,
                       radray::IntrusivePtr<radray::GpuTexture>& columns);
};
}  // namespace luciora
