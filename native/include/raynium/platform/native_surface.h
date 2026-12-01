#pragma once

#include <optional>
#include <radray/gpu/types.h>
#include <raynium/bridge.h>

namespace raynium::platform {
std::optional<radray::gpu::NativeSurfaceHandle> ResolveNativeSurface(const rn_swapchain_desc& desc) noexcept;
bool ValidateLiveSurface(const radray::gpu::NativeSurfaceHandle& surface) noexcept;
bool IsPlatformSurfacePresentable(const radray::gpu::NativeSurfaceHandle& surface) noexcept;
bool RequiresRecreateAfterHide(const radray::gpu::NativeSurfaceHandle& surface) noexcept;
}  // namespace raynium::platform
