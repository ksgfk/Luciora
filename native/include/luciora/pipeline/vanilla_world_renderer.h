#pragma once
#include <luciora/pipeline/world_renderer.h>
namespace luciora {
class VanillaWorldRenderer final : public WorldRenderer {
public:
    static radray::unique_ptr<VanillaWorldRenderer> Create(radray::DeviceContext& device, SrpShaderLibrary& library, const RendererConfig& config);
    std::string_view Id() const noexcept override;
    bool SupportsHdrScene() const noexcept override;
    bool RecordWorld(radray::RDGBuilder& graph, FrameTextureImports& imports, const CompiledWorldInput& input,
                     WorldGraphResources& resources) override;

private:
    VanillaWorldRenderer(Resources resources, const RendererConfig& config);
};
}  // namespace luciora
