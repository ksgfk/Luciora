#pragma once
#include "core/visible_scene.h"

#include <radray/runtime/surface_presenter.h>
#include "session/batch_envelope.h"

#include <cstdint>
#include <atomic>
#include <functional>
#include <span>

#include <radray/runtime/gpu_device.h>
#include <radray/runtime/render_graph_pipeline.h>
#include <radray/types.h>
#include "tape/command_tape.h"
#include "tape/output_pass.h"
#include "program/luisa_program.h"
#include "program/rhi_pipeline_library.h"
#include "geometry/static_geometry_registry.h"

namespace luciora {
class ModularFramePipeline final : public radray::RenderGraphFramePipeline {
public:
    static bool Create(
        radray::DeviceContext& device,
        const DeviceCaps& caps,
        std::string_view cacheDir,
        radray::unique_ptr<ModularFramePipeline>& out);
    RhiPipelineLibrary& ShaderLibrary() noexcept;
    LuisaShaderRuntime& LuisaRuntime() noexcept;
    TapeCompiler& BeginTape(radray::FrameSlot& slot);
    void SetTape(BatchEnvelope& input, FrameTapePlan& tape, radray::SurfaceFrame& surface, const std::function<void()>& consumed, uint64_t latencyId) noexcept;
    void ClearInput() noexcept;
    uint64_t SubmittedSequence() const noexcept;
    bool CompileTape(
        radray::FrameSlot& slot,
        TapeCompiler& compiler,
        const luciora_gpu_batch_desc& batch,
        luciora_gpu_renderer* owner,
        const StaticGeometryRegistry& meshes,
        VisibleScene& terrain);
    void Finish(radray::gpu::Device& device);
    radray::gpu::FenceStatus WaitFence(uint64_t sequence, uint64_t timeoutNs) noexcept;
    uint64_t SampleFence() const noexcept;
    bool HasInFlightReadbacks(uint64_t sequence) const noexcept;
    bool Collect(uint64_t sequence, radray::vector<HostBufferWrite>& writes, radray::vector<PublishedTimestamp>& timestamps);
    void MeasureBatch(radray::FrameSlot& slot, bool enabled, uint64_t packet);
    uint64_t GraphStartNs() const noexcept;
    uint64_t QueueEndNs() const noexcept;
    void RecordTelemetry(luciora_gpu_batch_telemetry report, uint64_t latencyId, const radray::SurfacePacer& pacer);
    void ResolveRetiredTelemetry(bool flush) noexcept;
    bool PopTelemetry(luciora_gpu_batch_telemetry& report);
    void Wait(radray::FrameSlot& slot) noexcept override;

private:
    // GPU objects reused by the slot's frames; written only after that slot's previous GPU work completed.
    struct SlotResources {
        FrameTimestamps Timestamps;
        FrameReadbacks Readbacks;
        radray::unique_ptr<TapeCompiler> Tape;
        bool TapeDirty{};
    };

    struct Measurement {
        luciora_gpu_batch_telemetry Report{};
        uint64_t LatencyId{};
        radray::SurfacePacer Pacer;
        bool Retired{};
    };

    ModularFramePipeline(
        radray::DeviceContext& device,
        radray::unique_ptr<RhiPipelineLibrary> shaders,
        radray::unique_ptr<LuisaShaderRuntime> luisa);

    void OnFrameSlotRetired(radray::FrameSlot& slot, const radray::RDGGpuTimingSnapshot& snapshot) noexcept override;
    void ExtractFrameData(radray::FrameSlot& slot) noexcept override;
    void SetupGraph(radray::RDGBuilder& graph, radray::FrameSlot& slot) noexcept override;
    bool SubmitFrame(radray::FrameSlot& slot, radray::RDGSubmitPlan& plan) noexcept override;

    radray::unique_ptr<RhiPipelineLibrary> _shaders;
    radray::unique_ptr<LuisaShaderRuntime> _luisa;
    radray::IntrusivePtr<radray::GpuBuffer> _terrainIndices;
    radray::IntrusivePtr<radray::GpuBuffer> _pendingTerrainIndices;
    bool _hasPendingTerrainIndices{};
    bool _recorded{};
    radray::array<SlotResources, 2> _slots;
    // Published once, owned by the scheduler through frontend shutdown.
    std::atomic<radray::gpu::Fence*> _submissionFence{};
    radray::SurfaceFrame* _surface{};
    const std::function<void()>* _consumed{};
    void OnFramePrepared(radray::FrameSlot&) noexcept override;
    bool _measure{};
    uint64_t _graphStartNs{};
    uint64_t _queueEndNs{};
    BatchEnvelope* _pending{};
    uint64_t _latencyId{};
    FrameTapePlan* _tape{};
    radray::deque<Measurement> _inFlightTelemetry;
    radray::deque<luciora_gpu_batch_telemetry> _readyTelemetry;
    uint64_t _submitted{};
};
}  // namespace luciora
