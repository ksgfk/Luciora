#pragma once
#include <luciora/atlas.h>
#include <luciora/resources/resource_warehouse.h>
#include <luciora/core/shader_binder.h>
namespace luciora {
class AtlasBlitter {
public:
    AtlasBlitter(ShaderAbiBinder& binder, gpu::Device& device) : _binder(binder), _device(device) {}
    ResourceStatus Queue(radray::FrameScheduler& scheduler, TextureRecord& target, uint32_t mip, bool clear, std::span<const luciora_atlas_sprite> sprites);

private:
    bool Blit(radray::RDGBuilder& graph, radray::RDGTextureHandle target, uint32_t mip, bool clear,
              radray::vector<std::byte>&& tiles, radray::vector<std::byte>&& pixels);
    ShaderAbiBinder& _binder;
    radray::gpu::Device& _device;
    std::unique_ptr<RasterProgram> _program;
    RasterProgram& Get(gpu::TextureFormat format);
};
}  // namespace luciora
