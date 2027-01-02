#include <luciora/core/surface_session.h>
#include <luciora/core/pcl_stats.h>
namespace luciora {
DeviceStatus SurfaceSession::Initialize(radray::FrameScheduler& scheduler, gpu::NativeSurfaceHandle window) {
    _presenter = radray::SurfacePresenter::Create(_device, scheduler, window).Release();
    if (_presenter) _pacer = _presenter->GetPacer();
    if (!_pacer) return Lost() ? DeviceStatus::Lost : DeviceStatus::Error;
    return DeviceStatus::Ok;
}

DeviceStatus SurfaceSession::Hide() noexcept {
    Cancel();
    _presenter->NotifyHidden();
    return Lost() ? DeviceStatus::Lost : DeviceStatus::Ok;
}

DeviceStatus SurfaceSession::Begin(const radray::SurfacePacingConfig& config, bool& paced) noexcept {
    using Mode = radray::LowLatencyMode;
    using Wait = radray::SurfacePacingStatus;
    if (_open) return DeviceStatus::Invalid;
    if (Lost()) return DeviceStatus::Lost;
    const auto mode = config.LowLatency.Mode;
    if (mode != Mode::Disabled && !_pacer.IsLowLatencySupported()) return DeviceStatus::Unsupported;
    _config = config;
    paced = false;
    if (mode == Mode::Disabled && !config.WaitTimeoutMs) {
        _open = true;
        return DeviceStatus::Ok;
    }
    auto id = _pacer.NextFrameId();
    if (!id) return Lost() ? DeviceStatus::Lost : DeviceStatus::Error;
    const auto result = _pacer.Wait(config, id);
    if (result == Wait::DeviceLost || Lost()) return DeviceStatus::Lost;
    if (result == Wait::Unsupported) return DeviceStatus::Unsupported;
    _id = id;
    _open = true;
    paced = result == Wait::Ready && _pacer.GetEffectiveLowLatencyMode() != Mode::Disabled &&
            (mode > Mode::ReflexOff || config.LowLatency.MinimumIntervalUs);
    return result == Wait::TimedOut ? DeviceStatus::Timeout : DeviceStatus::Ok;
}

void SurfaceSession::MarkStats(gpu::LatencyMarker marker) const noexcept {
#ifdef _WIN32
    if (_id && _stats) _stats->mark(_id, static_cast<uint32_t>(marker));
#endif
}

DeviceStatus SurfaceSession::SetMarker(uint64_t id, gpu::LatencyMarker marker) const noexcept {
    if (Lost()) return DeviceStatus::Lost;
    if (!_id && !_pacer.IsLowLatencySupported()) return DeviceStatus::Unsupported;
    if (!id || id != _id) return DeviceStatus::Invalid;
    _pacer.SetMarker(id, marker);
    MarkStats(marker);
    return DeviceStatus::Ok;
}

DeviceStatus SurfaceSession::Timings(std::span<gpu::LatencyTimingSample> samples, uint32_t& count) const noexcept {
    if (Lost()) return DeviceStatus::Lost;
    if (!_pacer.IsLowLatencySupported()) return DeviceStatus::Unsupported;
    count = static_cast<uint32_t>(_pacer.QueryTimings(samples));
    return DeviceStatus::Ok;
}

radray::SurfaceAcquireResult SurfaceSession::Acquire(uint32_t width, uint32_t height, bool recreate, bool& fallback) noexcept {
    auto result = _presenter->AcquireFrame({.Width = width, .Height = height, .AllowTearing = !_config.Vsync, .ForceRecreate = recreate, .Pacing = _config}, _id);
    fallback = _pacer.GetLowLatencyState() == radray::LowLatencySessionState::Fallback;
    return result;
}

radray::SurfacePresentStatus SurfaceSession::Present(radray::SurfaceFrame&& frame) noexcept {
    // The driver automatically surrounds Present with its own markers.
    MarkStats(gpu::LatencyMarker::PresentStart);
    auto result = _presenter->Present(std::move(frame));
    MarkStats(gpu::LatencyMarker::PresentEnd);
    return result;
}
}  // namespace luciora
