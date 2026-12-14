#pragma once

#include <luciora/pipeline/urp_effects.h>
#include <luciora/pipeline/world_renderer.h>

namespace luciora {
class UrpTonemap final {
public:
    static std::optional<UrpTonemap> Create(radray::gpu::Device& device, SrpShaderLibrary& library);
    bool Color(radray::RDGBuilder& graph, radray::Rect area, const KernelPass::Target& source, const KernelPass::Target& destination,
               const RendererConfig& config, bool load, radray::RDGTextureHandle display = {}, float headroom = 1.f, bool graded = false, radray::RDGTextureHandle exposure = {}) const;
    bool Depth(radray::RDGBuilder& graph, radray::Rect area, const KernelPass::Target& source, const KernelPass::Target& destination, bool load) const;

private:
    UrpTonemap(SrpShaderLibrary& library, const SrpMaterialPass& color, const SrpMaterialPass& depth, radray::gpu::Sampler* linear,
               uint32_t copy, uint32_t decode, uint32_t encode, uint32_t dual);
    SrpShaderLibrary& _library;
    const SrpMaterialPass& _color;
    const SrpMaterialPass& _depth;
    radray::gpu::Sampler* _linear;
    uint32_t _copy, _decode, _encode, _dual;
};

class UrpWorldRenderer final : public WorldRenderer {
public:
    static radray::unique_ptr<UrpWorldRenderer> Create(radray::DeviceContext& device, SrpShaderLibrary& session, const RendererConfig& config);
    std::string_view Id() const noexcept override;
    bool SupportsHdrScene() const noexcept override;
    bool RecordWorld(radray::RDGBuilder& graph, FrameTextureImports& imports, const CompiledWorldInput& input,
                     WorldGraphResources& resources) override;

private:
    UrpWorldRenderer(Resources resources, const RendererConfig& config, UrpTonemap transfer, UrpEffects effects);
    UrpEffects _effects;
    UrpTonemap _transfer;
};
}  // namespace luciora
