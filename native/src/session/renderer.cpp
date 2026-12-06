#include <luciora/session/renderer.h>

#include <algorithm>
#include <chrono>
#include <span>
#include <utility>

#include <radray/logger.h>
#include <radray/profiler.h>
#include <radray/scope_guard.h>
#include <radray/types.h>
#include <luciora/abi/exception.h>

namespace luciora {
radray::SurfaceFrameRequest SurfaceRequest(const lc_surface_state& surface) noexcept {
    radray::SurfaceFrameRequest request{.Width = surface.width, .Height = surface.height, .Vsync = (surface.flags & LC_SURFACE_STATE_VSYNC) != 0, .AllowTearing = (surface.flags & LC_SURFACE_STATE_ALLOW_TEARING) != 0, .ForceRecreate = (surface.flags & LC_SURFACE_STATE_RECREATE) != 0};
    if (surface.back_buffer_count) request.BackBufferCount = surface.back_buffer_count;
    request.MinimumIntervalUs = surface.minimum_interval_us;
    if (surface.flags & (LC_SURFACE_STATE_REFLEX | LC_SURFACE_STATE_REFLEX_BOOST)) {
        request.LatencyPacing = (surface.flags & LC_SURFACE_STATE_REFLEX_BOOST) ? radray::SurfaceLatencyPacing::ReflexBoost : radray::SurfaceLatencyPacing::Reflex;
        request.MaxFrameLatency = 1;
    } else if (surface.flags & LC_SURFACE_STATE_LOW_LATENCY) {
        request.LatencyPacing = radray::SurfaceLatencyPacing::Enabled;
        request.MaxFrameLatency = 1;
    } else if (surface.flags & LC_SURFACE_STATE_DISABLE_PACING) {
        request.LatencyPacing = radray::SurfaceLatencyPacing::Disabled;
    }
    return request;
}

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
    const radray::shared_ptr<SrpPackSource>& defaults,
    uint32_t flags,
    radray::unique_ptr<Renderer>& out) {
    RADRAY_PROFILE_SCOPE_N("Luciora.Renderer.Create");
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
    const auto capacity = [&](uint64_t mib, uint32_t stride) {
        const auto limit = caps.Limits.MaxBufferSize ? caps.Limits.MaxBufferSize : std::numeric_limits<uint32_t>::max();
        return static_cast<uint32_t>(std::min<uint64_t>(mib << 20, limit) / stride);
    };
    auto vertices = radray::VertexBufferPool::Create(
                        device.GetDevice(),
                        {
                            .VertexStride = 28,
                            .PageVertexCapacity = capacity(32, 28),
                            .AdditionalUsage = radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopySource,
                            .Layouts = layouts,
                            .Attributes = attributes,
                            .DebugNamePrefix = "TerrainVertices",
                            .MaxPageVertexCapacity = capacity(64, 28),
                        })
                        .Release();
    auto translucentVertices = radray::VertexBufferPool::Create(
                                   device.GetDevice(),
                                   {
                                       .VertexStride = 28,
                                       .PageVertexCapacity = capacity(16, 28),
                                       .AdditionalUsage = radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopySource,
                                       .Layouts = layouts,
                                       .Attributes = attributes,
                                       .DebugNamePrefix = "TranslucentVertices",
                                       .MaxPageVertexCapacity = capacity(512, 28),
                                   })
                                   .Release();
    auto quadPool = radray::IndexBufferPool::Create(
                        device.GetDevice(),
                        {
                            .PageIndexCapacity = capacity(2, 4),
                            .AdditionalUsage = radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopySource,
                            .DebugNamePrefix = "QuadIndices",
                            .MaxPageIndexCapacity = capacity(16, 4),
                        })
                        .Release();
    auto indices = radray::IndexBufferPool::Create(
                       device.GetDevice(),
                       {
                           .PageIndexCapacity = capacity(8, 4),
                           .AdditionalUsage = radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopySource,
                           .DebugNamePrefix = "TranslucentIndices",
                           .MaxPageIndexCapacity = capacity(128, 4),
                       })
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
    RADRAY_PROFILE_SCOPE_N("Luciora.Renderer.Finish");
    _pipeline->Finish(_device.GetDevice());
    _scheduler->WaitIdle();
    _pipeline->ResolveRetiredTelemetry(true);
}

bool Renderer::HasSurface() const noexcept { return bool(_presenter); }

radray::SurfacePacer Renderer::GetPacer() const noexcept { return _pacer; }

bool Renderer::AttachSurface(const radray::gpu::NativeSurfaceHandle& surface) {
    if (_presenter || IsTerminal()) return false;
    _presenter = radray::SurfacePresenter::Create(_device, *_scheduler, surface).Release();
    if (!_presenter) return false;
    _pacer = _presenter->GetPacer();
    return true;
}

void Renderer::DetachSurface() {
    _pacer = {};
    _presenter.reset();
}

bool Renderer::SubmitFrame(
    lc_renderer* owner,
    BatchEnvelope& envelope,
    FrameExecution& result,
    const std::function<bool()>& collect, const std::function<void()>& consumed) {
    auto& device = _device.GetDevice();
    const auto fail = [&] {
        _poisoned = true;
        if (device.IsDeviceLost()) result.Flags |= LC_SUBMIT_FLAG_DEVICE_LOST;
        return false;
    };
    const auto& batch = envelope.Batch;
    if (_poisoned || device.IsDeviceLost()) return fail();
    if (_presenter && (batch.surface.flags & LC_SURFACE_STATE_HIDDEN)) _presenter->NotifyHidden();
    const auto& resources = envelope.Resources;
    const bool pendingWork = batch.view_count || batch.query_count || batch.world_count ||
                             !envelope.Shadows.empty() || !resources.TextureUploads.empty() || !resources.BufferUploads.empty();
    const bool changes = !resources.MaterialChanges.empty() || !resources.RemovedModelMeshes.empty() || !resources.RetiredPipelines.empty();
    if (!batch.command_bytes && !pendingWork && !changes && !_staticGeometry->HasPending()) return true;
    const auto latencyId = batch.latency_frame_id;
    const bool measure = (batch.flags & LC_BATCH_MEASURE) != 0;
    const auto now = [measure]() -> uint64_t {
        return measure ? uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count()) : 0;
    };
    const auto start = now();
    auto& slot = _scheduler->BeginFrame();
    const auto waited = now();
    auto& retired = envelope.Resources.RetiredPipelines;
    if (!retired.empty()) {
        for (auto& pipeline : retired) slot.Emplace<radray::unique_ptr<ImmediatePipeline>>(std::move(pipeline));
        retired.clear();
    }
    if (device.IsDeviceLost()) return fail();
    if (!collect()) return fail();
    if (!envelope.Resources.MaterialChanges.empty()) {
        _pipeline->ShaderLibrary().Apply(envelope.Resources.MaterialChanges, slot);
        if (device.IsDeviceLost()) return fail();
    }
    for (auto id : resources.RemovedModelMeshes) RemoveModelMesh(id);
    if (!batch.command_bytes && !pendingWork && !_staticGeometry->HasUploads()) {
        _staticGeometry->RetireGeometry(slot);
        // No upcoming submission will retire this slot. Drain older users before
        // releasing the assets and resetting its linear allocations.
        _scheduler->WaitIdle();
        return collect();
    }
    auto& tape = _pipeline->BeginTape(slot);
    const bool geometryWork = _staticGeometry->HasPending();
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
    const auto& surface = batch.surface;
    const bool visible = tape.HasBlit() && (surface.flags & LC_SURFACE_STATE_VISIBLE) && surface.width && surface.height;
    const bool offscreen = pendingWork || geometryWork || tape.HasOffscreenCommands();
    if (!visible && !offscreen) return true;
    if (measure) {
        RADRAY_PROFILE_SCOPE_N("Luciora.Benchmark.BatchMetrics");
        tape.Measure(result.Metrics);
        _terrain.MeasureGeometry(result.Metrics);
        _staticGeometry->MeasureGeometry(result.Metrics);
    }
    const auto prepared = now();
    radray::SurfaceFrame image;
    const bool markSubmit = visible && latencyId;
    if (markSubmit) _pacer.SetMarker(latencyId, radray::gpu::LatencyMarker::RenderSubmitStart);
    bool submitEnded{};
    auto closeSubmit = radray::MakeScopeGuard([&]() noexcept {
        if (markSubmit && !submitEnded) _pacer.SetMarker(latencyId, radray::gpu::LatencyMarker::RenderSubmitEnd);
    });
    if (visible) {
        auto request = SurfaceRequest(surface);
        request.LatencyFrameId = latencyId;
        auto acquired = _presenter->AcquireFrame(request);
        if (acquired.Status == radray::SurfaceAcquireStatus::DeviceLost || acquired.Status == radray::SurfaceAcquireStatus::Unsupported) return fail();
        image = std::move(acquired.Frame);
    }
    if (!image.HasImage() && !offscreen) return true;
    _pipeline->MeasureBatch(slot, measure, envelope.Sequence);
    _pipeline->SetTape(envelope, tape, image, consumed, image.HasImage() && latencyId && _pacer.IsLowLatencyActive() ? latencyId : 0);
    auto clear = radray::MakeScopeGuard([&]() noexcept { _pipeline->ClearInput(); });
    const auto before = _pipeline->SubmittedSequence();
    const auto run = _scheduler->RunFrame();
    if (markSubmit) {
        _pacer.SetMarker(latencyId, radray::gpu::LatencyMarker::RenderSubmitEnd);
        submitEnded = true;
    }
    if (_pipeline->SubmittedSequence() != before) result.Sequence = _pipeline->SubmittedSequence();
    if (run == radray::FrameRunResult::DeviceLost) return fail();
    uint64_t hostPresentStart{};
    if (image.HasImage()) {
        const auto presentStart = now();
        if (latencyId) _pacer.SetMarker(latencyId, radray::gpu::LatencyMarker::PresentStart);
        const auto status = _presenter->Present(std::move(image));
        if (latencyId) _pacer.SetMarker(latencyId, radray::gpu::LatencyMarker::PresentEnd);
        if (status == radray::SurfacePresentStatus::DeviceLost) return fail();
        result.Presented = status == radray::SurfacePresentStatus::Presented;
        if (result.Presented && envelope.NativeSubmitNs)
            hostPresentStart = batch.host_submit_ns + (presentStart - envelope.NativeSubmitNs);
    }
    const auto finished = now();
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
        result.PresentNs = visible ? finished - queueEnd : 0;
        _pipeline->RecordTelemetry({envelope.Sequence, 0, 0, 0, result.WaitNs, result.PrepareNs, result.RdgNs, result.PresentNs, result.Metrics, hostPresentStart, 0, 0}, result.Presented ? latencyId : 0, _pacer);
    }
    return true;
}

bool Renderer::SetActiveWorldRenderer(std::string_view id) { return _pipeline->WorldRenderers().SetActive(id); }
}  // namespace luciora
