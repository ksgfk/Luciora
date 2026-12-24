#pragma once

#include <cstdint>

#include <radray/gpu/swap_chain.h>
#include <radray/runtime/rdg.h>
#include <luciora/shader/rhi_program.h>

namespace luciora {
struct HdrPresentationParams {
    float PaperWhiteScale{1}, UiWhiteScale{1}, Headroom{1};
};

class LuisaShaderRuntime;
class RhiPipelineLibrary;

class OutputPassResources final {
public:
    static bool TransferCanvas(radray::RDGBuilder& graph, LuisaShaderRuntime& luisa, radray::RDGTextureHandle source,
                               radray::RDGTextureHandle destination, bool linearSource);
    static bool CompositeUi(radray::RDGBuilder& graph, LuisaShaderRuntime& luisa, radray::RDGTextureHandle mirror,
                            radray::RDGTextureHandle ui, radray::RDGTextureHandle& display, bool hdr);
    static bool Accepts(const RhiProgramData& family, bool requireScaling = false);
    static void AddPass(
        radray::RDGBuilder& graph,
        RhiPipelineLibrary& shaders,
        LuisaShaderRuntime& luisa,
        radray::RDGTextureHandle source,
        radray::RDGTextureHandle destination,
        uint32_t width,
        uint32_t height,
        uint32_t sourceMip = 0,
        bool flip = false,
        radray::gpu::SwapChainFormat format = radray::gpu::SwapChainFormat::BT709_G22_8BIT,
        HdrPresentationParams params = {},
        radray::RDGTextureHandle world = {},
        radray::RDGTextureHandle ui = {});
};
}  // namespace luciora
