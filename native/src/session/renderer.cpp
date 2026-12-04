#include <raynium/session/renderer.h>

#include <algorithm>
#include <chrono>
#include <span>
#include <utility>

#include <radray/logger.h>
#include <radray/profiler.h>
#include <radray/scope_guard.h>
#include <radray/types.h>
#include <raynium/abi/exception.h>

namespace raynium {
Renderer::Renderer(
    radray::DeviceContext& device,
    radray::unique_ptr<radray::FrameScheduler> scheduler,
    radray::unique_ptr<radray::VertexBufferPool> vertices,
    radray::unique_ptr<radray::VertexBufferPool> translucentVertices,
    radray::unique_ptr<radray::IndexBufferPool> quadPool,
    radray::unique_ptr<radray::IndexBufferPool> indices,
    radray::unique_ptr<StaticGeometryRegistry> staticGeometry,
    ModularFramePipeline* pipeline)
    : _device(device),
      _scheduler(std::move(scheduler)),
      _terrain(device, std::move(vertices), std::move(translucentVertices), std::move(quadPool), std::move(indices)),
      _staticGeometry(std::move(staticGeometry)),
      _pipeline(pipeline) {}

ModularFramePipeline& Renderer::Pipeline() noexcept {
    return *_pipeline;
}

BufferPool& Renderer::Buffers() noexcept {
    return _buffers;
}

bool Renderer::IsTerminal() const noexcept {
    return _poisoned || _device.GetDevice().IsDeviceLost();
}

bool Renderer::UpsertModelMesh(
    int32_t meshId,
    std::span<const radray::byte> vertices,
    uint32_t vertexCount,
    uint32_t indexCount,
    uint32_t& pageId) {
    return !IsTerminal() && _staticGeometry->Upsert(meshId, vertices, vertexCount, indexCount, pageId);
}

bool Renderer::RemoveModelMesh(int32_t meshId) {
    return _staticGeometry->Remove(meshId);
}

bool Renderer::SupportsWireframe() const noexcept {
    return _pipeline->Resources().SupportsWireframe();
}

radray::DeviceContext& Renderer::Runtime() noexcept {
    return _device;
}

bool Renderer::Create(
    radray::DeviceContext& device,
    const radray::shared_ptr<const SrpPackSource>& defaults,
    uint32_t flags,
    radray::unique_ptr<Renderer>& out) {
    RADRAY_PROFILE_SCOPE_N("Raynium.Renderer.Create");
    if (out) RADRAY_ABORT("Renderer output occupied");
    const auto& caps = device.GetDevice().GetCapabilities();
    bool indirect = false;
    if (!SelectTerrainSubmission(flags, caps, indirect)) return false;
    const radray::array layouts{
        radray::gpu::VertexBufferLayout{0, 28, radray::gpu::VertexStepMode::Vertex},
        radray::gpu::VertexBufferLayout{1, 16, radray::gpu::VertexStepMode::Instance},
    };
    const radray::array attributes{
        radray::VertexInputAttribute{0, 0, "POSITION", 0, radray::gpu::VertexFormat::FLOAT32X3},
        radray::VertexInputAttribute{0, 12, "COLOR", 0, radray::gpu::VertexFormat::UNORM8X4},
        radray::VertexInputAttribute{0, 16, "TEXCOORD", 0, radray::gpu::VertexFormat::FLOAT32X2},
        radray::VertexInputAttribute{0, 24, "TEXCOORD", 1, radray::gpu::VertexFormat::UINT16X2},
        radray::VertexInputAttribute{1, 0, "TEXCOORD", 2, radray::gpu::VertexFormat::SINT32X3},
        radray::VertexInputAttribute{1, 12, "TEXCOORD", 3, radray::gpu::VertexFormat::UINT32},
    };
    constexpr uint64_t kTargetPageBytes = 512ull << 20;
    const auto pageBytes = caps.Limits.MaxBufferSize ? std::min(kTargetPageBytes, caps.Limits.MaxBufferSize) : kTargetPageBytes;
    auto vertices = radray::VertexBufferPool::Create(
                        device.GetDevice(),
                        {
                            .VertexStride = 28,
                            .PageVertexCapacity = uint32_t(pageBytes / 28),
                            .AdditionalUsage = radray::gpu::BufferUse::Resource,
                            .Layouts = layouts,
                            .Attributes = attributes,
                            .DebugNamePrefix = "TerrainVertices",
                        })
                        .Release();
    auto translucentVertices = radray::VertexBufferPool::Create(
                                   device.GetDevice(),
                                   {
                                       .VertexStride = 28,
                                       .PageVertexCapacity = uint32_t(pageBytes / 28),
                                       .AdditionalUsage = radray::gpu::BufferUse::Resource,
                                       .Layouts = layouts,
                                       .Attributes = attributes,
                                       .DebugNamePrefix = "TranslucentVertices",
                                   })
                                   .Release();
    auto quadPool = radray::IndexBufferPool::Create(
                        device.GetDevice(),
                        {.PageIndexCapacity = (16u << 20) / sizeof(uint32_t), .AdditionalUsage = radray::gpu::BufferUse::Resource, .DebugNamePrefix = "QuadIndices"})
                        .Release();
    auto indices = radray::IndexBufferPool::Create(
                       device.GetDevice(),
                       {.PageIndexCapacity = (128u << 20) / sizeof(uint32_t), .AdditionalUsage = radray::gpu::BufferUse::Resource, .DebugNamePrefix = "TranslucentIndices"})
                       .Release();
    if (!vertices || !translucentVertices || !quadPool || !indices) return false;
    radray::unique_ptr<StaticGeometryRegistry> staticGeometry;
    if (!StaticGeometryRegistry::Create(device.GetDevice(), staticGeometry)) return false;
    radray::unique_ptr<ModularFramePipeline> pipeline;
    if (!ModularFramePipeline::Create(device, defaults, indirect, pipeline)) return false;
    auto* borrowed = pipeline.get();
    auto scheduler = radray::FrameScheduler::Create(device, std::move(pipeline), 2).Release();
    if (!scheduler) return false;
    auto renderer = radray::unique_ptr<Renderer>(new Renderer(
        device,
        std::move(scheduler),
        std::move(vertices),
        std::move(translucentVertices),
        std::move(quadPool),
        std::move(indices),
        std::move(staticGeometry),
        borrowed));
    if (!renderer->_buffers.Prewarm(device.GetDevice())) return false;
    out = std::move(renderer);
    return true;
}

Renderer::~Renderer() noexcept try {
    _scheduler->WaitIdle();
    _staticGeometry->Reset();
    _terrain.Reset();
} catch (...) {
    AbortUnexpectedException("Renderer::~Renderer");
}

void Renderer::Finish() {
    RADRAY_PROFILE_SCOPE_N("Raynium.Renderer.Finish");
    _recordingTape = nullptr;
    _pipeline->Finish(_device.GetDevice());
    _scheduler->WaitIdle();
}

bool Renderer::HasSurface() const noexcept { return _presenter.has_value(); }

bool Renderer::AttachSurface(const radray::gpu::NativeSurfaceHandle& surface) {
    if (_presenter || IsTerminal()) return false;
    _config = {.Surface = surface};
    _host = {};
    _presenter.emplace(_device, _config);
    _pipeline->RegisterPresenter(*_presenter);
    return true;
}

void Renderer::DetachSurface() {
    if (!_presenter) return;
    _scheduler->DrainSubmittedCommands();
    // Presentation may enqueue additional queue work after the frame's completion fence.
    if (!_device.GetDevice().IsDeviceLost()) _device.GetQueue().Wait();
    _presenter.reset();
}

bool Renderer::SubmitFrame(
    rn_renderer* owner,
    BatchEnvelope& envelope,
    FrameExecution& result,
    const std::function<bool()>& collect) {
    auto& device = _device.GetDevice();
    const auto fail = [&] {
        _poisoned = true;
        if (device.IsDeviceLost()) result.Flags |= RN_SUBMIT_FLAG_DEVICE_LOST;
        return false;
    };
    const auto& batch = envelope.Batch;
    bool submittedCaptures = false;
    auto cancelCaptures = radray::MakeScopeGuard([&]() noexcept {
        if (!submittedCaptures && batch.capture_count) {
            _pipeline->CancelUnsubmittedCaptures({batch.captures, batch.capture_count});
        }
    });
    if (_poisoned || device.IsDeviceLost()) return fail();
    const auto& resources = envelope.Resources;
    const bool pendingWork = batch.view_count || batch.capture_count || batch.query_count || batch.world_count ||
                             !envelope.Shadows.empty() || !resources.MaterialChanges.empty() || !resources.RemovedModelMeshes.empty() ||
                             !resources.RetiredPipelines.empty() || !resources.TextureUploads.empty() || !resources.BufferUploads.empty() ||
                             _staticGeometry->HasPending();
    if (!batch.command_bytes && !pendingWork) return true;
    const bool measure = (batch.flags & RN_BATCH_MEASURE) != 0;
    const auto now = [measure]() -> uint64_t {
        return measure ? uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()) : 0;
    };
    const auto start = now();
    auto& slot = _scheduler->BeginFrame();
    const auto waited = now();
    auto& retired = envelope.Resources.RetiredPipelines;
    if (!retired.empty()) {
        slot.Emplace<radray::vector<radray::unique_ptr<ImmediatePipeline>>>(std::move(retired));
        retired.clear();
    }
    if (device.IsDeviceLost()) return fail();
    if (!collect()) return fail();
    if (!envelope.Resources.MaterialChanges.empty()) {
        _pipeline->ShaderLibrary().Apply(envelope.Resources.MaterialChanges, slot);
        if (device.IsDeviceLost()) return fail();
    }
    _pipeline->MeasureBatch(slot, measure, envelope.Sequence);
    // Skipped attempts reuse the begun slot. Replace its CPU plan until a queue submission advances it.
    if (!_recordingTape) _recordingTape = slot.Emplace<std::optional<TapeCompiler>>();
    auto& tape = _recordingTape->emplace(slot, _framePlans);
    for (auto id : envelope.Resources.RemovedModelMeshes) RemoveModelMesh(id);
    _staticGeometry->BeginSlot();
    _terrain.BeginSlotViews({batch.views, batch.view_count}, slot);
    std::pmr::vector<GeometryUpload> uploads(&slot.GetScratchMemoryResource());
    if (!_staticGeometry->PrepareQuadIndices(_terrain, slot, uploads) ||
        !tape.PrepareViews(batch, _terrain, _pipeline->Resources(), _pipeline->UsesIndirect()) ||
        !_pipeline->CompileTape(slot, tape, batch, owner, *_staticGeometry, _terrain) || (tape.HasBlit() && !_presenter)) {
        RADRAY_ERR_LOG("Invalid command tape or view");
        return fail();
    }
    _staticGeometry->FlushPending(slot, uploads);
    tape.FinishUploads(uploads);
    TerrainFrame frame{};
    frame.Uploads = &envelope.Resources;
    frame.ShadowWrites = envelope.Shadows;
    const auto& surface = batch.surface;
    const bool visible = tape.HasBlit() && (surface.flags & RN_SURFACE_STATE_VISIBLE) && surface.width && surface.height;
    const bool offscreen = pendingWork || tape.HasOffscreenCommands();
    if (!visible && !offscreen) return true;
    if (_presenter) {
        if (visible && (surface.flags & RN_SURFACE_STATE_RECREATE)) {
            DetachSurface();
            _presenter.emplace(_device, _config);
            _pipeline->RegisterPresenter(*_presenter);
        }
        if (visible) {
            using Flag = radray::gpu::SwapChainFlag;
            _config.Flags = Flag::Waitable;
            if (surface.flags & RN_SURFACE_STATE_VSYNC)
                _config.Flags |= Flag::Vsync;
            else if (surface.flags & RN_SURFACE_STATE_ALLOW_TEARING)
                _config.Flags |= Flag::AllowTearing;
            _presenter->SetConfig(_config);
        }
        if (visible) _host = {surface.width, surface.height, true};
        _host.Visible = visible;
        _presenter->UpdateHostState(_host);
    }
    if (measure) {
        RADRAY_PROFILE_SCOPE_N("Raynium.Benchmark.BatchMetrics");
        tape.Measure(result.Metrics);
        _terrain.MeasureGeometry(result.Metrics);
        _staticGeometry->MeasureGeometry(result.Metrics);
    }
    const auto prepared = now();
    _pipeline->SetTape(frame, tape, batch.capture_count != 0);
    auto clear = radray::MakeScopeGuard([&]() noexcept { _pipeline->ClearInput(); });
    _pipeline->SetPresentation(_presenter ? &*_presenter : nullptr, !visible);
    const auto before = _pipeline->SubmittedSequence();
    auto run = _scheduler->RunFrame();
    using Run = radray::FrameRunResult;
    using Status = radray::gpu::SwapChainStatus;
    const auto status = visible ? _presenter->GetLastStatus() : Status::Success;
    const bool fatal = status == Status::Error || status == Status::Unsupported || status == Status::InvalidArgument || status == Status::DeviceLost;
    result.Presented = visible && run == Run::Submitted && (status == Status::Success || status == Status::Suboptimal);
    if (run == Run::Skipped && !fatal && offscreen) {
        _host.Visible = false;
        _presenter->UpdateHostState(_host);
        _pipeline->SetPresentation(&*_presenter, true);
        run = _scheduler->RunFrame();
    }
    const auto finished = now();
    if (_pipeline->SubmittedSequence() != before) {
        _recordingTape = nullptr;
        result.Sequence = _pipeline->SubmittedSequence();
        submittedCaptures = true;
    }
    if (fatal || run == Run::DeviceLost) return fail();
    if (run == Run::Skipped) return true;
    if (measure) {
        const auto usage = slot.GetMemoryUsage();
        const auto pages = _pipeline->GetUploadPageUsage(slot);
        auto& metrics = result.Metrics;
        metrics.slot_index = slot.GetIndex();
        metrics.linear_initial_bytes = usage.InitialBytes;
        metrics.linear_overflow_calls = usage.LinearOverflow.Calls;
        metrics.linear_overflow_bytes = usage.LinearOverflow.Bytes;
        metrics.scratch_growth_calls = usage.ScratchGrowth.Calls;
        metrics.scratch_growth_bytes = usage.ScratchGrowth.Bytes;
        metrics.staging_used = pages.StagingUsed;
        metrics.staging_capacity = pages.StagingCapacity;
        metrics.dynamic_used = pages.DynamicUsed;
        metrics.dynamic_capacity = pages.DynamicCapacity;
        const auto graphStart = _pipeline->GraphStartNs();
        const auto queueEnd = _pipeline->QueueEndNs();
        result.WaitNs = (waited - start) + (graphStart - prepared);
        result.PrepareNs = prepared - waited;
        result.RdgNs = queueEnd - graphStart;
        result.PresentNs = visible && _host.Visible ? finished - queueEnd : 0;
        _pipeline->RecordTelemetry({envelope.Sequence, 0, 0, 0, result.WaitNs, result.PrepareNs, result.RdgNs, result.PresentNs, result.Metrics});
    }
    return true;
}

bool Renderer::SetActiveWorldRenderer(std::string_view id) { return _pipeline->WorldRenderers().SetActive(id); }
}  // namespace raynium
