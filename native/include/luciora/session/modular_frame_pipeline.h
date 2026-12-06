#pragma once

#include <radray/runtime/surface_presenter.h>
#include <luciora/session/batch_envelope.h>

#include <cstdint>
#include <atomic>
#include <functional>
#include <span>

#include <radray/runtime/gpu_device.h>
#include <radray/runtime/render_graph_pipeline.h>
#include <radray/types.h>
#include <luciora/tape/command_tape.h>
#include <luciora/tape/output_pass.h>
#include <luciora/shader/srp_shader_library.h>
#include <luciora/pipeline/scriptable_renderer.h>
#include <luciora/scene/terrain_residency.h>

namespace luciora {
class ModularFramePipeline final : public radray::RenderGraphFramePipeline {
public:
    static bool Create(
        radray::DeviceContext& device,
        const radray::shared_ptr<SrpPackSource>& defaults,
        bool indirect,
        radray::unique_ptr<ModularFramePipeline>& out);
    bool UsesIndirect() const noexcept;
    MeshPassResources& Resources() noexcept;
    SrpShaderLibrary& ShaderLibrary() noexcept;
    WorldRendererRegistry& WorldRenderers() noexcept;
    TapeCompiler& BeginTape(radray::FrameSlot& slot);
    void SetTape(BatchEnvelope& input, FrameTapePlan& tape, radray::SurfaceFrame& surface, const std::function<void()>& consumed, uint64_t latencyId) noexcept;
    void ClearInput() noexcept;
    uint64_t SubmittedSequence() const noexcept;
    bool CompileTape(
        radray::FrameSlot& slot,
        TapeCompiler& compiler,
        const lc_batch_desc& batch,
        lc_renderer* owner,
        const StaticGeometryRegistry& meshes,
        const TerrainResidency& terrain);
    void Finish(radray::gpu::Device& device);
    radray::gpu::FenceStatus WaitFence(uint64_t sequence, uint64_t timeoutNs) noexcept;
    uint64_t SampleFence() const noexcept;
    bool HasInFlightReadbacks(uint64_t sequence) const noexcept;
    bool Collect(uint64_t sequence, radray::vector<HostBufferWrite>& writes, radray::vector<PublishedTimestamp>& timestamps);
    void MeasureBatch(radray::FrameSlot& slot, bool enabled, uint64_t packet);
    uint64_t GraphStartNs() const noexcept;
    uint64_t QueueEndNs() const noexcept;
    void RecordTelemetry(lc_batch_telemetry report, uint64_t latencyId, const radray::SurfacePacer& pacer);
    void ResolveRetiredTelemetry(bool flush) noexcept;
    bool PopTelemetry(lc_batch_telemetry& report);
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
        lc_batch_telemetry Report{};
        uint64_t LatencyId{};
        radray::SurfacePacer Pacer;
        bool Retired{};
    };

    ModularFramePipeline(
        radray::DeviceContext& device,
        radray::unique_ptr<SrpShaderLibrary> shaders,
        radray::unique_ptr<MeshPassResources> resources,
        radray::unique_ptr<MeshPassResources> urpResources,
        bool indirect);

    void OnFrameSlotRetired(radray::FrameSlot& slot, const radray::RDGGpuTimingSnapshot& snapshot) noexcept override;
    void ExtractFrameData(radray::FrameSlot& slot) noexcept override;
    void SetupGraph(radray::RDGBuilder& graph, radray::FrameSlot& slot) noexcept override;
    bool SubmitFrame(radray::FrameSlot& slot, radray::RDGSubmitPlan& plan) noexcept override;

    radray::unique_ptr<SrpShaderLibrary> _shaders;
    WorldRendererRegistry _worldRenderers;
    radray::unique_ptr<MeshPassResources> _resources;
    radray::unique_ptr<MeshPassResources> _urpResources;
    radray::array<SlotResources, 2> _slots;
    // Published once, owned by the scheduler through frontend shutdown.
    std::atomic<radray::gpu::Fence*> _submissionFence{};
    radray::SurfaceFrame* _surface{};
    const std::function<void()>* _consumed{};
    void OnFramePrepared(radray::FrameSlot&) noexcept override;
    bool _measure{};
    uint64_t _graphStartNs{};
    uint64_t _queueEndNs{};
    bool _indirect{};
    BatchEnvelope* _pending{};
    uint64_t _latencyId{};
    FrameTapePlan* _tape{};
    radray::deque<Measurement> _inFlightTelemetry;
    radray::deque<lc_batch_telemetry> _readyTelemetry;
    uint64_t _submitted{};
};
}  // namespace luciora
