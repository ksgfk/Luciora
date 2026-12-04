#pragma once

#include <optional>
#include <radray/gpu/swap_chain.h>
#include <raynium/bridge.h>

namespace raynium::platform {
std::optional<radray::gpu::NativeSurfaceHandle> ResolveNativeSurface(const rn_surface_handle& desc) noexcept;
}  // namespace raynium::platform
