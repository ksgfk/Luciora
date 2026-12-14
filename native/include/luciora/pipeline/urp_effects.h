#pragma once

#include <cstdint>
#include <optional>
#include <radray/runtime/gpu_resource.h>
#include <radray/types.h>
#include <luciora/pipeline/urp_exposure.h>
#include <luciora/pipeline/urp_history.h>
#include <luciora/pipeline/urp_indirect.h>
#include <luciora/pipeline/urp_shadows.h>
#include <luciora/pipeline/urp_ripples.h>
#include <luciora/pipeline/urp_visibility.h>
#include <luciora/pipeline/world_renderer.h>

namespace luciora {
class UrpEffects final {
public:
    static std::optional<UrpEffects> Create(radray::gpu::Device& device, SrpShaderLibrary& library);
    bool PrepareWorld(WorldDraws& draws, const RendererConfig& config);
    bool Media(WorldDraws& draws, const RasterPassPlan::Target& depth, const UrpVisibility& visibility);
    bool Sky(WorldDraws& draws, const RasterPassPlan::Target& color, const RasterPassPlan::Target& depth);

    bool Light(WorldDraws& draws, RasterPassPlan::Target& color, const RasterPassPlan::Target& depth, const RendererConfig& config, UrpVisibility& visibility, bool atmosphere);
    bool Motes(WorldDraws& draws, const RasterPassPlan::Target& color, const RasterPassPlan::Target& depth, radray::RDGTextureHandle velocity) const;
    bool Snapshot(WorldDraws& draws, const RasterPassPlan::Target& color, const RasterPassPlan::Target& depth, bool enabled) const;
    bool UseTemporal(WorldDraws& draws, const RendererConfig& config, uint32_t width, uint32_t height);
    bool Resolved() const noexcept;
    const TemporalReprojection& MotionFrame() const noexcept;
    bool ResolveTemporal(WorldDraws& draws, RasterPassPlan::Target& color, RasterPassPlan::Target& depth, radray::RDGTextureHandle velocity, float sharpness);
    bool Lens(WorldDraws& draws, RasterPassPlan::Target& color, const RasterPassPlan::Target& depth, const RendererConfig& config) const;
    bool Meter(WorldDraws& draws, const RasterPassPlan::Target& color, bool enabled);
    bool Bloom(WorldDraws& draws, const RasterPassPlan::Target& color, float strength) const;

private:
    bool Reflectance(WorldDraws& draws);
    bool Probe(WorldDraws& draws, bool enabled) const;
    struct Programs {
        const SrpMaterialPass *Sky, *Clouds, *Down, *Up, *Snapshot, *Temporal, *SkyProbe, *HiZ, *Local;
    };
    UrpEffects(SrpShaderLibrary& library, Programs programs, UrpShadows shadows, radray::gpu::Sampler* linear);
    UrpViewHistory _unresolvedView;
    TemporalReprojection _motion{};
    std::optional<UrpHistory> _history, _cloudHistory, _fogHistory;
    std::optional<UrpExposure> _exposure;
    std::optional<UrpRipples> _waves;
    radray::IntrusivePtr<radray::GpuTexture> _ggxEnergy, _opticalColumns;
    bool _resolved{};
    UrpIndirect _indirect;
    UrpShadows _shadows;
    SrpShaderLibrary& _library;
    Programs _programs;
    radray::gpu::Sampler* _linear;
};
}  // namespace luciora
