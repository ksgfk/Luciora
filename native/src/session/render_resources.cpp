#include <raynium/session/render_resources.h>

#include <algorithm>
#include <utility>

#include <radray/logger.h>
#include <radray/profiler.h>
#include <radray/types.h>

#include <raynium/platform/native_surface.h>

namespace raynium {
namespace {
radray::gpu::PresentMode ToPresentMode(rn_present_mode mode) {
    return mode == RN_PRESENT_FIFO ? radray::gpu::PresentMode::FIFO : radray::gpu::PresentMode::Immediate;
}
}  // namespace

Swapchain::Swapchain(radray::unique_ptr<radray::gpu::SwapChain> chain, radray::gpu::NativeSurfaceHandle surface)
    : _chain(std::move(chain)), _surface(surface) {}

bool Swapchain::Create(radray::DeviceContext& runtime, const rn_swapchain_desc& desc, radray::unique_ptr<Swapchain>& out) {
    if (out) RADRAY_ABORT("Swapchain output occupied");
    auto surface = platform::ResolveNativeSurface(desc);
    if (!surface) return false;
    auto& device = runtime.GetDevice();
    if (!device.QueryTextureSupport({radray::gpu::TextureDimension::Dim2D, radray::gpu::TextureFormat::BGRA8_UNORM, radray::gpu::TextureUse::RenderTarget}).Supported) {
        RADRAY_ERR_LOG("Device does not support BGRA8 swapchain output");
        return false;
    }
    auto chain = device.CreateSwapChain({
                                            .PresentQueue = &runtime.GetQueue(),
                                            .Surface = *surface,
                                            .Width = desc.width,
                                            .Height = desc.height,
                                            .BackBufferCount = 3,
                                            .Format = radray::gpu::TextureFormat::BGRA8_UNORM,
                                            .PresentMode = ToPresentMode(desc.present_mode),
                                        })
                     .Release();
    if (!chain) return false;
    if (chain->GetDesc().Format != radray::gpu::TextureFormat::BGRA8_UNORM) RADRAY_ABORT("Swapchain did not retain BGRA8 output format");
    out = radray::unique_ptr<Swapchain>(new Swapchain(std::move(chain), *surface));
    return true;
}

bool Swapchain::Matches(const radray::gpu::NativeSurfaceHandle& surface) const noexcept {
    if (_surface == surface) return true;
    RADRAY_ERR_LOG("Swapchain surface cannot change");
    return false;
}

bool Swapchain::Resize(const rn_swapchain_desc& desc) {
    if (!_chain->Recreate(desc.width, desc.height, radray::gpu::TextureFormat::BGRA8_UNORM, ToPresentMode(desc.present_mode))) {
        MarkSurfaceLost();
        RADRAY_ERR_LOG("Cannot recreate BGRA8 swapchain");
        return false;
    }
    _recovery.reset();
    return true;
}

std::optional<rn_present_outcome> Swapchain::PrepareAcquire(bool skipPresent) noexcept {
    if (skipPresent || !platform::IsPlatformSurfacePresentable(_surface)) {
        if (!_recovery && platform::RequiresRecreateAfterHide(_surface)) _recovery = RN_PRESENT_RECREATE;
        return RN_PRESENT_SKIPPED;
    }
    return _recovery;
}

void Swapchain::MarkSurfaceLost() noexcept {
    _recovery = RN_PRESENT_SURFACE_LOST;
}

bool Swapchain::Validate() const {
    if (!platform::ValidateLiveSurface(_surface)) {
        RADRAY_ERR_LOG("Invalid native swapchain surface");
        return false;
    }
    return true;
}

radray::gpu::SwapChain& Swapchain::Chain() const noexcept {
    return *_chain;
}
}  // namespace raynium
