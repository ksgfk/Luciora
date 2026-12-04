#pragma once

#include <cstdint>
#include <functional>
#include <memory_resource>
#include <span>

#include <radray/runtime/frame_scheduler.h>
#include <radray/runtime/gpu_device.h>
#include <radray/types.h>
#include <raynium/session/batch_envelope.h>
#include <raynium/tape/immediate_pipeline.h>
#include <raynium/session/modular_frame_pipeline.h>
#include <raynium/scene/static_geometry_registry.h>

namespace raynium {
struct FrameExecution {
    uint64_t Sequence{};
    bool Presented{};
    uint32_t Flags{};
    uint64_t WaitNs{};
    uint64_t PrepareNs{};
    uint64_t RdgNs{};
    uint64_t PresentNs{};
    rn_frame_metrics Metrics{};
};

class Renderer final {
public:
    ~Renderer() noexcept;
    static bool Create(
        radray::DeviceContext& device,
        const radray::shared_ptr<const SrpPackSource>& defaults,
        uint32_t flags,
        radray::unique_ptr<Renderer>& out);
    ModularFramePipeline& Pipeline() noexcept;
    bool SetActiveWorldRenderer(std::string_view id);
    BufferPool& Buffers() noexcept;
    bool SubmitFrame(
        rn_renderer* owner,
        BatchEnvelope& envelope,
        FrameExecution& result,
        const std::function<bool()>& collect);
    bool AttachSurface(const radray::gpu::NativeSurfaceHandle& surface);
    bool HasSurface() const noexcept;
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
    bool SupportsWireframe() const noexcept;
    radray::DeviceContext& Runtime() noexcept;

private:
    Renderer(
        radray::DeviceContext& device,
        radray::unique_ptr<radray::FrameScheduler> scheduler,
        radray::unique_ptr<radray::VertexBufferPool> vertices,
        radray::unique_ptr<radray::VertexBufferPool> translucentVertices,
        radray::unique_ptr<radray::IndexBufferPool> quadPool,
        radray::unique_ptr<radray::IndexBufferPool> indices,
        radray::unique_ptr<StaticGeometryRegistry> staticGeometry,
        ModularFramePipeline* pipeline);

    radray::DeviceContext& _device;
    std::pmr::unsynchronized_pool_resource _framePlans{{.max_blocks_per_chunk = 4, .largest_required_pool_block = 512 * 1024}};
    radray::unique_ptr<radray::FrameScheduler> _scheduler;
    TerrainResidency _terrain;
    radray::unique_ptr<StaticGeometryRegistry> _staticGeometry;
    ModularFramePipeline* _pipeline{};
    BufferPool _buffers;
    std::optional<radray::SurfacePresenter> _presenter;
    radray::SurfacePresenterConfig _config{};
    radray::SurfaceHostState _host{};
    std::optional<TapeCompiler>* _recordingTape{};
    bool _poisoned{};
};
}  // namespace raynium
