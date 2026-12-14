#include <luciora/pipeline/vanilla_world_renderer.h>
#include <utility>

namespace luciora {
VanillaWorldRenderer::VanillaWorldRenderer(Resources resources, const RendererConfig& config) : WorldRenderer(std::move(resources), config) {}
radray::unique_ptr<VanillaWorldRenderer> VanillaWorldRenderer::Create(radray::DeviceContext& device, SrpShaderLibrary& library, const RendererConfig& config) {
    auto resources = Resources::Create(device, library, false);
    if (!resources) return {};
    return radray::unique_ptr<VanillaWorldRenderer>(new VanillaWorldRenderer(std::move(*resources), config));
}
std::string_view VanillaWorldRenderer::Id() const noexcept { return "luciora:vanilla"; }
bool VanillaWorldRenderer::SupportsHdrScene() const noexcept { return false; }

bool VanillaWorldRenderer::RecordWorld(radray::RDGBuilder& graph, FrameTextureImports& imports, const CompiledWorldInput& input,
                                       WorldGraphResources& resources) {
    const auto& frame = input.Frame;
    resources.View = frame.view;
    RasterPassPlan::Target color{frame.color}, depth{frame.depth};
    return RecordGeometry(graph, imports, input, resources, color, depth,
                          {frame.area.x, frame.area.y, frame.area.width, frame.area.height});
}
}  // namespace luciora
