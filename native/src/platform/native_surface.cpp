#include <raynium/platform/native_surface.h>

#include <radray/logger.h>
#include <radray/platform.h>

namespace raynium::platform {
std::optional<radray::gpu::NativeSurfaceHandle> ResolveNativeSurface(const rn_surface_handle& desc) noexcept {
    if (desc.reserved) {
        RADRAY_ERR_LOG("Invalid native surface reserved field");
        return std::nullopt;
    }
    switch (desc.surface_type) {
        case RN_SURFACE_NONE:
            if (!desc.display && !desc.window) return radray::gpu::NativeSurfaceHandle{};
            break;
#ifdef RADRAY_PLATFORM_WINDOWS
        case RN_SURFACE_WIN32:
            if (!desc.display && desc.window)
                return radray::gpu::NativeSurfaceHandle{radray::gpu::NativeSurfaceType::Win32, nullptr, reinterpret_cast<void*>(desc.window)};
            break;
#endif
#ifdef RADRAY_ENABLE_XLIB
        case RN_SURFACE_XLIB:
            if (desc.display && desc.window && desc.window <= UINT32_MAX)
                return radray::gpu::NativeSurfaceHandle{radray::gpu::NativeSurfaceType::Xlib, reinterpret_cast<void*>(desc.display), reinterpret_cast<void*>(desc.window)};
            break;
#endif
#ifdef RADRAY_ENABLE_WAYLAND
        case RN_SURFACE_WAYLAND:
            if (desc.display && desc.window)
                return radray::gpu::NativeSurfaceHandle{radray::gpu::NativeSurfaceType::Wayland, reinterpret_cast<void*>(desc.display), reinterpret_cast<void*>(desc.window)};
            break;
#endif
        default: break;
    }
    RADRAY_ERR_LOG("Unsupported or invalid native surface type {}", static_cast<uint32_t>(desc.surface_type));
    return std::nullopt;
}

}  // namespace raynium::platform
