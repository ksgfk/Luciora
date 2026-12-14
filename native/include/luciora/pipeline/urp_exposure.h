#pragma once

#include <chrono>
#include <optional>
#include <luciora/pipeline/world_renderer.h>

namespace luciora {
class UrpExposure final {
public:
    static std::optional<UrpExposure> Create(radray::gpu::Device& device);
    static bool Build(SrpShaderLibrary& library, const MaterialArchetype& material, radray::RDGBuilder& graph, radray::RDGTextureHandle scene,
                      radray::RDGTextureHandle previous, radray::RDGTextureHandle output, float seconds, bool reset);
    radray::RDGTextureHandle Meter(SrpShaderLibrary& library, WorldDraws& draws, radray::RDGTextureHandle scene);

private:
    explicit UrpExposure(radray::array<radray::IntrusivePtr<radray::GpuTexture>, 2> images);
    radray::array<radray::IntrusivePtr<radray::GpuTexture>, 2> _images;
    std::chrono::steady_clock::time_point _last{};
    uint32_t _read{}, _environment{}, _frame{};
};
}  // namespace luciora
