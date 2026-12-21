#pragma once

#include <optional>
#include <radray/gpu/swap_chain.h>
#include <luciora/gpu.h>

namespace luciora::platform {
std::optional<radray::gpu::NativeSurfaceHandle> ResolveNativeSurface(const luciora_gpu_surface_handle& desc) noexcept;
}  // namespace luciora::platform
