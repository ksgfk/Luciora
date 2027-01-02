#include "runtime_context.h"
#include "features/atlas_blitter.h"
#include "frame_session.h"
#include <luciora/core/pcl_stats.h>
#ifdef _WIN32
#include <radray/win32_headers.h>
#endif

namespace gpu = radray::gpu;
using luciora::DeviceStatus;

namespace {
gpu::NativeSurfaceHandle windowHandle(void* hwnd) noexcept {
    return hwnd ? gpu::NativeSurfaceHandle{gpu::NativeSurfaceType::Win32, nullptr, hwnd} : gpu::NativeSurfaceHandle{};
}
}  // namespace

luciora_runtime::luciora_runtime() = default;
luciora_runtime::~luciora_runtime() = default;

DeviceStatus luciora_runtime::Initialize(const luciora_runtime_desc& desc) {
#ifdef _WIN32
    if (desc.CompatibleHwnd && !IsWindow(static_cast<HWND>(desc.CompatibleHwnd))) return DeviceStatus::Invalid;
#else
    return DeviceStatus::Unsupported;
#endif
    const auto backend = desc.Backend == LUCIORA_BACKEND_D3D12 ? gpu::GpuBackend::D3D12 : gpu::GpuBackend::Vulkan;
    const bool validation = (desc.Flags & LUCIORA_RUNTIME_VALIDATION) != 0;
    auto init = Core.Initialize(backend, windowHandle(desc.CompatibleHwnd), validation);
    if (init != DeviceStatus::Ok) return init;
    auto& device = *Core.Device;
    Resources = std::make_unique<luciora::ResourceWarehouse>(device, validation);
    Atlas = std::make_unique<luciora::AtlasBlitter>(*Core.Shaders, device.GetDevice());
    Ui = std::make_unique<luciora::UiFeature>(*Core.Shaders, device.GetDevice());
    auto pipeline = radray::make_unique<luciora::FrameSession>(device, *Resources, *Ui);
    Frames = pipeline.get();
    Scheduler = radray::FrameScheduler::Create(device, std::move(pipeline), luciora::FrameSession::Slots).Release();
    if (!Scheduler) return DeviceStatus::Error;
#ifdef _WIN32
    if (desc.Flags & LUCIORA_RUNTIME_PCL_STATS) {
        Stats = std::make_unique<luciora::PclStats>();
        Stats->start();
    }
#endif
    return DeviceStatus::Ok;
}

luciora::PclStats* luciora_runtime::GetStats() const noexcept {
#ifdef _WIN32
    return Stats.get();
#else
    return nullptr;
#endif
}

luciora_surface::luciora_surface(luciora_runtime& runtime)
    : Runtime(runtime), Frame{*runtime.Frames, *runtime.Scheduler}, Session(*runtime.Core.Device, runtime.GetStats()) {}

luciora_surface::~luciora_surface() { Frame.Session.Cancel(); }

DeviceStatus luciora_surface::Initialize(void* hwnd) {
#ifdef _WIN32
    if (!IsWindow(static_cast<HWND>(hwnd))) return DeviceStatus::Invalid;
#endif
    return Session.Initialize(*Runtime.Scheduler, windowHandle(hwnd));
}
