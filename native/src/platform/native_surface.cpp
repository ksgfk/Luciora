#include <raynium/platform/native_surface.h>

#include <radray/logger.h>
#include <radray/platform.h>

#ifdef RADRAY_PLATFORM_WINDOWS
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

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

bool IsPlatformSurfacePresentable(const radray::gpu::NativeSurfaceHandle& surface) noexcept {
#ifdef RADRAY_PLATFORM_WINDOWS
    if (surface.Type == radray::gpu::NativeSurfaceType::Win32) {
        const auto window = static_cast<HWND>(const_cast<void*>(surface.Handle));
        RECT bounds{};
        return IsWindow(window) && IsWindowVisible(window) && !IsIconic(window) &&
               GetClientRect(window, &bounds) && bounds.right > bounds.left && bounds.bottom > bounds.top;
    }
#else
    (void)surface;
#endif
    return true;
}

}  // namespace raynium::platform
