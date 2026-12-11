#pragma once

#include <luciora/pipeline/world_renderer.h>

namespace luciora {
class WorldOit final {
public:
    static radray::shared_ptr<const radray::gpu::TiledPassLayout> CreateLayout(radray::gpu::Device& device,
                                                                               radray::gpu::TextureFormat color, radray::gpu::TextureFormat depth);
    static bool Record(WorldDraws& draws, SrpShaderLibrary& library,
                       const radray::shared_ptr<const radray::gpu::TiledPassLayout>& layout,
                       RasterPassPlan::Target color, RasterPassPlan::Target depth);
};
}  // namespace luciora
