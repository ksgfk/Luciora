#pragma once
#include <luciora/core/device_context.h>
#include <radray/runtime/surface_presenter.h>
namespace luciora {
class PclStats;
class SurfaceSession {
public:
    explicit SurfaceSession(radray::DeviceContext& device, PclStats* stats) : _device(device), _stats(stats) {}
    DeviceStatus Initialize(radray::FrameScheduler& scheduler, gpu::NativeSurfaceHandle window);
    DeviceStatus Begin(const radray::SurfacePacingConfig& config, bool& paced) noexcept;
    void Cancel() noexcept {
        _id = 0;
        _open = false;
    }
    DeviceStatus Hide() noexcept;
    uint64_t Id() const noexcept { return _id; }
    DeviceStatus SetMarker(uint64_t id, gpu::LatencyMarker marker) const noexcept;
    DeviceStatus Timings(std::span<gpu::LatencyTimingSample> samples, uint32_t& count) const noexcept;
    radray::SurfaceAcquireResult Acquire(uint32_t width, uint32_t height, bool recreate, bool& fallback) noexcept;
    radray::SurfacePresentStatus Present(radray::SurfaceFrame&& frame) noexcept;

private:
    radray::DeviceContext& _device;
    bool Lost() const noexcept { return _device.GetDevice().IsDeviceLost(); }
    PclStats* _stats;
    radray::unique_ptr<radray::SurfacePresenter> _presenter;
    radray::SurfacePacer _pacer;
    radray::SurfacePacingConfig _config{};
    uint64_t _id{};
    bool _open{};
    void MarkStats(gpu::LatencyMarker marker) const noexcept;
};
}  // namespace luciora
