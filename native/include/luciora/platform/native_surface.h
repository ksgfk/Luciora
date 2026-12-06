#pragma once

#include <optional>
#include <radray/gpu/swap_chain.h>
#include <luciora/bridge.h>

namespace luciora::platform {
std::optional<radray::gpu::NativeSurfaceHandle> ResolveNativeSurface(const lc_surface_handle& desc) noexcept;
}  // namespace luciora::platform
