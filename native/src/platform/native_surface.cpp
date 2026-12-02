#include <raynium/platform/native_surface.h>

#include <radray/logger.h>
#include <radray/platform.h>

namespace raynium::platform {
std::optional<radray::gpu::NativeSurfaceHandle> ResolveNativeSurface(const rn_swapchain_desc& desc) noexcept {
    if (desc.struct_size != sizeof(desc) || desc.reserved || !desc.width || !desc.height ||
        desc.width > 16384 || desc.height > 16384 || desc.present_mode > RN_PRESENT_FIFO) {
        RADRAY_ERR_LOG("Invalid swapchain descriptor, dimensions or present mode");
        return std::nullopt;
    }
    switch (desc.surface_type) {
#ifdef RADRAY_PLATFORM_WINDOWS
        case RN_SURFACE_WIN32:
            if (!desc.display && desc.window)
                return radray::gpu::NativeSurfaceHandle{radray::gpu::NativeSurfaceType::Win32, nullptr, reinterpret_cast<void*>(desc.window)};
            break;
#endif
#ifdef RADRAY_ENABLE_X11
        case RN_SURFACE_XLIB:
            if (desc.display && desc.window && desc.window <= UINT32_MAX)
                return radray::gpu::NativeSurfaceHandle{radray::gpu::NativeSurfaceType::Xlib, reinterpret_cast<void*>(desc.display), reinterpret_cast<void*>(desc.window)};
            break;
        case RN_SURFACE_X11:
            if (desc.display && desc.window && desc.window <= UINT32_MAX)
                return radray::gpu::NativeSurfaceHandle{radray::gpu::NativeSurfaceType::X11, reinterpret_cast<void*>(desc.display), reinterpret_cast<void*>(desc.window)};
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
