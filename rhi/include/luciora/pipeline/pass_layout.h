#pragma once

#include <tuple>
#include <radray/gpu/tiled_pass.h>
#include <luciora/abi/resource_handles.h>

namespace luciora {
// The frontend creates the compatible layout. Only the render worker selects load actions.
class PassLayout final {
public:
    static radray::unique_ptr<PassLayout> Create(radray::gpu::Device& device, const luciora_gpu_pass_layout_desc& desc);
    const radray::shared_ptr<const radray::gpu::TiledPassLayout>& Compatible() const noexcept;
    radray::shared_ptr<const radray::gpu::TiledPassLayout> Execution(uint64_t clears, uint64_t discards, uint64_t dontLoad);

private:
    explicit PassLayout(radray::shared_ptr<const radray::gpu::TiledPassLayout> compatible);
    radray::shared_ptr<const radray::gpu::TiledPassLayout> _compatible;
    radray::map<std::tuple<uint64_t, uint64_t, uint64_t>, radray::shared_ptr<const radray::gpu::TiledPassLayout>> _executions;
};
}  // namespace luciora

struct luciora_gpu_pass_layout : luciora::ResourceHandle<luciora_gpu_pass_layout> {
    radray::unique_ptr<luciora::PassLayout> Impl;
};
