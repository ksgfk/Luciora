#pragma once

#include <cstdint>
#include <optional>

#include <radray/runtime/gpu_device.h>
#include <radray/runtime/rdg.h>
#include <radray/types.h>
#include <raynium/bridge.h>

namespace raynium {
class Swapchain final {
public:
    static bool Create(radray::DeviceContext& runtime, const rn_swapchain_desc& desc, radray::unique_ptr<Swapchain>& out);
    bool Matches(const radray::gpu::NativeSurfaceHandle& surface) const noexcept;
    bool Resize(const rn_swapchain_desc& desc);
    // An outcome skips back-buffer acquisition while the rest of the frame runs.
    std::optional<rn_present_outcome> PrepareAcquire(bool skipPresent) noexcept;
    void MarkSurfaceLost() noexcept;
    radray::gpu::SwapChain& Chain() const noexcept;

private:
    Swapchain(radray::unique_ptr<radray::gpu::SwapChain> chain, radray::gpu::NativeSurfaceHandle surface);

    radray::unique_ptr<radray::gpu::SwapChain> _chain;
    bool _surfaceLost{};
    bool _needsRecreate{};
    radray::gpu::NativeSurfaceHandle _surface{};
};
}  // namespace raynium
