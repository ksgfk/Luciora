#pragma once
#include "core/visible_scene.h"
#include "world/world_pipeline.h"

#include <radray/runtime/surface_presenter.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <mutex>
#include <span>

#include <radray/runtime/frame_scheduler.h>
#include <radray/runtime/gpu_device.h>
#include <radray/types.h>
#include "abi/device_info.h"
#include "graph/buffer_pool.h"
#include "session/batch_envelope.h"
#include "program/immediate_pipeline.h"
#include "session/modular_frame_pipeline.h"
#include "geometry/static_geometry_registry.h"

namespace luciora {
radray::SurfaceFrameRequest SurfaceRequest(const luciora_gpu_surface_state& surface) noexcept;
struct FrameExecution {
    uint64_t Sequence{};
    bool Presented{};
    uint32_t Flags{};
    uint64_t WaitNs{};
    uint64_t PrepareNs{};
    uint64_t RdgNs{};
    uint64_t PresentNs{};
    luciora_gpu_frame_metrics Metrics{};
};

class Renderer final {
public:
    ~Renderer() noexcept;
    static bool Create(
        radray::DeviceContext& device,
        const DeviceCaps& caps,
        std::string_view cacheDir,
        uint32_t flags,
        radray::unique_ptr<Renderer>& out);
    [[nodiscard]] const DeviceCaps& Caps() const noexcept;
    ModularFramePipeline& Pipeline() noexcept;
    bool LockWorldRenderer(std::string_view id, luciora_gpu_extraction_profile& profile);
    bool ConfigureWorldRenderer(std::string_view id, std::string_view json);
    BufferPool& Buffers() noexcept;
    bool SubmitFrame(
        luciora_gpu_renderer* owner,
        BatchEnvelope& envelope,
        FrameExecution& result,
        const std::function<bool()>& collect, const std::function<void()>& consumed);
    bool AttachSurface(const radray::gpu::NativeSurfaceHandle& surface);
    radray::SurfacePacer GetPacer() const noexcept;
    bool HasSurface() const noexcept;
    bool SetHdrConfig(const luciora_gpu_hdr_config& config);
    luciora_gpu_display_status DisplayStatus() const;
    void DetachSurface();
    bool IsTerminal() const noexcept;
    void Finish();
    bool UpsertModelMesh(
        int32_t meshId,
        std::span<const radray::byte> vertices,
        uint32_t vertexCount,
        uint32_t indexCount,
        uint32_t& pageId);
    bool RemoveModelMesh(int32_t meshId);
    radray::DeviceContext& Runtime() noexcept;

private:
    Renderer(
        radray::DeviceContext& device,
        const DeviceCaps& caps,
        radray::unique_ptr<radray::FrameScheduler> scheduler,
        radray::unique_ptr<StaticGeometryRegistry> staticGeometry,
        ModularFramePipeline* pipeline);

    radray::DeviceContext& _device;
    DeviceCaps _caps;
    radray::unique_ptr<radray::FrameScheduler> _scheduler;
    VisibleScene _visibleScene;
    radray::unique_ptr<StaticGeometryRegistry> _staticGeometry;
    ModularFramePipeline* _pipeline{};
    BufferPool _buffers;
    radray::unique_ptr<radray::SurfacePresenter> _presenter;
    radray::SurfacePacer _pacer;
    radray::SurfaceAcquireResult AcquireSurface(radray::SurfaceFrameRequest request, FrameTapePlan& tape, bool displayChanged);
    mutable std::mutex _displayMutex;
    luciora_gpu_hdr_config _hdr{LUCIORA_GPU_HDR_MODE_AUTO, 0, 0, 0};
    luciora_gpu_display_status _status{LUCIORA_GPU_DISPLAY_SDR, 0, 0, 0, 203, 1000, 203};
    std::optional<radray::gpu::DisplayDescriptor> _display;
    std::optional<radray::gpu::SwapChainFormat> _appliedFormat;
    luciora_gpu_hdr_mode _lastMode{LUCIORA_GPU_HDR_MODE_OFF};
    radray::string _worldPipelineId;
    radray::unique_ptr<WorldPipeline> _worldPipeline;
    luciora_gpu_extraction_profile _worldProfile{};
    bool _worldLocked{};
    bool _worldHdr{};
    bool _revalidate{true};
    bool _poisoned{};
};
}  // namespace luciora
