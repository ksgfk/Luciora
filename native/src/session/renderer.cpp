#include "session/renderer.h"

#include <algorithm>
#include <chrono>
#include <span>
#include <utility>

#include <radray/logger.h>
#include <radray/profiler.h>
#include <radray/scope_guard.h>
#include <radray/types.h>
#include "abi/exception.h"
#include "world/world_pipeline_registry.h"
#include "world/world_renderer.h"

namespace luciora {
radray::SurfaceFrameRequest SurfaceRequest(const luciora_gpu_surface_state& surface) noexcept {
    radray::SurfaceFrameRequest request{.Width = surface.width, .Height = surface.height, .Vsync = (surface.flags & LUCIORA_GPU_SURFACE_STATE_VSYNC) != 0, .AllowTearing = (surface.flags & LUCIORA_GPU_SURFACE_STATE_ALLOW_TEARING) != 0, .ForceRecreate = (surface.flags & LUCIORA_GPU_SURFACE_STATE_RECREATE) != 0};
    if (surface.back_buffer_count) request.BackBufferCount = surface.back_buffer_count;
    request.MinimumIntervalUs = surface.minimum_interval_us;
    if (surface.flags & (LUCIORA_GPU_SURFACE_STATE_REFLEX | LUCIORA_GPU_SURFACE_STATE_REFLEX_BOOST)) {
        request.LatencyPacing = (surface.flags & LUCIORA_GPU_SURFACE_STATE_REFLEX_BOOST) ? radray::SurfaceLatencyPacing::ReflexBoost : radray::SurfaceLatencyPacing::Reflex;
        request.MaxFrameLatency = 1;
    } else if (surface.flags & LUCIORA_GPU_SURFACE_STATE_LOW_LATENCY) {
        request.LatencyPacing = radray::SurfaceLatencyPacing::Enabled;
        request.MaxFrameLatency = 1;
    } else if (surface.flags & LUCIORA_GPU_SURFACE_STATE_DISABLE_PACING) {
        request.LatencyPacing = radray::SurfaceLatencyPacing::Disabled;
    }
    return request;
}

Renderer::Renderer(
    radray::DeviceContext& device,
    const DeviceCaps& caps,
    radray::unique_ptr<radray::FrameScheduler> scheduler,
    radray::unique_ptr<StaticGeometryRegistry> staticGeometry,
    ModularFramePipeline* pipeline)
    : _device(device),
      _caps(caps),
      _scheduler(std::move(scheduler)),
      _staticGeometry(std::move(staticGeometry)),
      _pipeline(pipeline) {}

const DeviceCaps& Renderer::Caps() const noexcept {
    return _caps;
}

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

radray::DeviceContext& Renderer::Runtime() noexcept {
    return _device;
}

bool Renderer::Create(
    radray::DeviceContext& device,
    const DeviceCaps& caps,
    std::string_view cacheDir,
    uint32_t flags,
    radray::unique_ptr<Renderer>& out) {
    RADRAY_PROFILE_SCOPE_N("Luciora.Renderer.Create");
    if (out) RADRAY_ABORT("Renderer output occupied");
    if (flags == LUCIORA_GPU_RENDERER_INDIRECT &&
        (!caps.IndirectDraw || !caps.IndirectFirstInstance || caps.MaxDrawIndirectCount <= 1)) {
        RADRAY_ERR_LOG("Requested multi-draw indirect submission is unavailable");
        return false;
    }
    radray::unique_ptr<StaticGeometryRegistry> staticGeometry;
    if (!StaticGeometryRegistry::Create(device.GetDevice(), caps.MaxBufferSize, staticGeometry)) return false;
    radray::unique_ptr<ModularFramePipeline> pipeline;
    if (!ModularFramePipeline::Create(device, caps, cacheDir, pipeline)) return false;
    auto* borrowed = pipeline.get();
    auto scheduler = radray::FrameScheduler::Create(device, std::move(pipeline), 2).Release();
    if (!scheduler) return false;
    auto renderer = radray::unique_ptr<Renderer>(new Renderer(
        device,
        caps,
        std::move(scheduler),
        std::move(staticGeometry),
        borrowed));
    if (!renderer->_buffers.Prewarm(device.GetDevice())) return false;
    out = std::move(renderer);
    return true;
}

Renderer::~Renderer() noexcept try {
    _scheduler->WaitIdle();
    if (_worldPipeline) _worldPipeline->OnDeactivate();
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
    _display.reset();
    _revalidate = true;
    std::lock_guard lock(_displayMutex);
    _status = {LUCIORA_GPU_DISPLAY_SDR, 0, 0, 0, 203, 1000, 203};
    _appliedFormat.reset();
}

bool Renderer::SubmitFrame(
    luciora_gpu_renderer* owner,
    BatchEnvelope& envelope,
    FrameExecution& result,
    const std::function<bool()>& collect, const std::function<void()>& consumed) {
    auto& device = _device.GetDevice();
    const auto fail = [&] {
        _poisoned = true;
        if (device.IsDeviceLost()) result.Flags |= LUCIORA_GPU_SUBMIT_FLAG_DEVICE_LOST;
        return false;
    };
    const auto& batch = envelope.Batch;
    if (batch.surface.flags & LUCIORA_GPU_SURFACE_STATE_DISPLAY_CHANGED) _revalidate = true;
    if (_poisoned || device.IsDeviceLost()) return fail();
    if (!_worldLocked || !_worldPipeline) {
        RADRAY_ERR_LOG("SubmitFrame requires luciora_gpu_lock_world_renderer before frame submission");
        return false;
    }
    if (_presenter && (batch.surface.flags & LUCIORA_GPU_SURFACE_STATE_HIDDEN)) _presenter->NotifyHidden();
    auto& resources = envelope.Resources;
    const bool pendingWork = batch.query_count || !envelope.Shadows.empty() || !resources.TextureUploads.empty() || !resources.BufferUploads.empty();
    const bool changes = !resources.MaterialChanges.empty() || !resources.Warmup.empty() || !resources.RemovedModelMeshes.empty() || !resources.RetiredPipelines.empty();
    if (!batch.command_bytes && !pendingWork && !changes && !_staticGeometry->HasPending()) return true;
    const auto latencyId = batch.latency_frame_id;
    const bool measure = (batch.flags & LUCIORA_GPU_BATCH_MEASURE) != 0;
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
    _pipeline->ShaderLibrary().Apply(envelope.Resources.MaterialChanges, slot);
    if (!envelope.Resources.Warmup.empty()) {
        for (auto* pipeline : envelope.Resources.Warmup) {
            if (!pipeline->Prewarm()) {
                RADRAY_ERR_LOG("Unable to prepare a RenderPearl subpass pipeline");
                return fail();
            }
        }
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
    tape.Pipeline = _worldPipeline.get();
    const bool geometryWork = _staticGeometry->HasPending();
    _staticGeometry->BeginSlot();
    if (!_pipeline->CompileTape(slot, tape, batch, owner, *_staticGeometry, _visibleScene) || (tape.HasBlit() && !_presenter)) {
        RADRAY_ERR_LOG("Invalid command tape");
        return fail();
    }
    if (_worldProfile.terrain_layout == LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA &&
        tape.WorldFrame().UsesImprovedTransparency()) {
        RADRAY_ERR_LOG(
            "World renderer '{}' rejects Improved Transparency (Tiled OIT) (worldTiledPass={}, sceneFlag={}); classic ordered transparency is required",
            _worldPipelineId,
            tape.WorldFrame().HasWorldTiledPass,
            tape.WorldFrame().Scene ? tape.WorldFrame().Scene->View().use_improved_transparency : 0u);
        return fail();
    }
    if (measure) {
        RADRAY_PROFILE_SCOPE_N("Luciora.Benchmark.BatchMetrics");
        _staticGeometry->MeasureGeometry(result.Metrics);
    }
    _staticGeometry->FlushPending(slot, resources.BufferUploads);
    const auto& surface = batch.surface;
    const bool visible = tape.HasBlit() && (surface.flags & LUCIORA_GPU_SURFACE_STATE_VISIBLE) && surface.width && surface.height;
    const bool offscreen = pendingWork || geometryWork || tape.HasOffscreenCommands();
    if (!visible && !offscreen) return true;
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
        auto acquired = AcquireSurface(request, tape, _revalidate);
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
        if (result.Presented) {
            RADRAY_PROFILE_FRAME();
            if (envelope.NativeSubmitNs)
                hostPresentStart = batch.host_submit_ns + (presentStart - envelope.NativeSubmitNs);
        }
    }
    const auto finished = now();
    if (measure) {
        const auto usage = slot.GetMemoryUsage();
        const auto pages = _pipeline->GetUploadPageUsage(slot);
        auto& metrics = result.Metrics;
        tape.Measure(metrics);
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
        _pipeline->RecordTelemetry({envelope.Sequence, 0, 0, 0, result.WaitNs, result.PrepareNs, result.RdgNs, result.PresentNs, result.Metrics, hostPresentStart, 0, 0, {}}, result.Presented ? latencyId : 0, _pacer);
    }
    return true;
}

bool Renderer::SetHdrConfig(const luciora_gpu_hdr_config& config) {
    const auto valid = [](float n, float lo, float hi) { return n == 0 || (n >= lo && n <= hi); };
    if (config.hdr_mode > LUCIORA_GPU_HDR_MODE_HDR10 || !valid(config.peak_nits, 400, 4000) ||
        !valid(config.paper_white_nits, 80, 500) || !valid(config.ui_nits, 80, 400)) {
        RADRAY_ERR_LOG("Invalid HDR presentation configuration");
        return false;
    }
    std::lock_guard lock(_displayMutex);
    _hdr = config;
    return true;
}

luciora_gpu_display_status Renderer::DisplayStatus() const {
    std::lock_guard lock(_displayMutex);
    return _status;
}

radray::SurfaceAcquireResult Renderer::AcquireSurface(radray::SurfaceFrameRequest request, FrameTapePlan& tape, bool displayChanged) {
    using radray::gpu::SwapChainFormat;
    if (displayChanged) _display = _presenter->GetDisplayDesc();
    const auto display = _display.value_or(radray::gpu::DisplayDescriptor{});
    luciora_gpu_hdr_config config;
    {
        std::lock_guard lock(_displayMutex);
        config = _hdr;
    }
    const auto peak = config.peak_nits > 0 ? config.peak_nits : (display.MaxLuminance > 0 ? display.MaxLuminance : 1000.0f);
    const auto paper = std::min(peak, config.paper_white_nits > 0 ? config.paper_white_nits : (display.SdrWhiteLevelNits > 0 ? display.SdrWhiteLevelNits : 203.0f));
    const auto ui = config.ui_nits > 0 ? config.ui_nits : std::min(paper, 203.0f);
    constexpr auto kSdr = SwapChainFormat::BT709_G22_8BIT;
    constexpr auto kScRgb = SwapChainFormat::BT709_G10_16BIT;
    constexpr auto kHdr10 = SwapChainFormat::BT2020_G2084_10BIT;
    const bool hdr = _worldHdr && config.hdr_mode != LUCIORA_GPU_HDR_MODE_OFF && display.HdrSupported;
    const radray::array formats{config.hdr_mode == LUCIORA_GPU_HDR_MODE_HDR10 ? kHdr10 : kScRgb, config.hdr_mode == LUCIORA_GPU_HDR_MODE_HDR10 ? kScRgb : kHdr10, kSdr};
    size_t index = hdr ? 0 : 2;
    request.ForceRecreate |= displayChanged;
    if (hdr && !displayChanged && _lastMode == config.hdr_mode && _appliedFormat)
        index = std::find(formats.begin(), formats.end(), *_appliedFormat) - formats.begin();
    radray::SurfaceAcquireResult result;
    for (; index < formats.size(); ++index) {
        request.Format = formats[index];
        request.HdrMetadata.reset();
        if (request.Format == kHdr10) request.HdrMetadata = display.MakeHdr10Metadata(paper, peak);
        result = _presenter->AcquireFrame(request);
        if (result.Status != radray::SurfaceAcquireStatus::Unsupported) break;
        RADRAY_WARN_LOG("Unsupported presentation format {}", request.Format);
    }
    if (result.Frame.HasImage()) {
        if (_appliedFormat != request.Format) RADRAY_INFO_LOG("Luciora display output={} paper={} peak={} UI={} nits", request.Format, paper, peak, ui);
        _appliedFormat = request.Format;
        _lastMode = config.hdr_mode;
        _revalidate = false;
        tape.OutputFormat = request.Format;
        tape.Presentation = {paper / 80.0f, ui / 80.0f, peak / paper};
        std::lock_guard lock(_displayMutex);
        _status = {request.Format == kScRgb ? LUCIORA_GPU_DISPLAY_SCRGB : request.Format == kHdr10 ? LUCIORA_GPU_DISPLAY_HDR10
                                                                                                   : LUCIORA_GPU_DISPLAY_SDR,
                   uint32_t(display.HdrSupported), display.SdrWhiteLevelNits, display.MaxLuminance, paper, peak, ui};
    }
    return result;
}

bool Renderer::ConfigureWorldRenderer(std::string_view id, std::string_view json) {
    if (!_worldLocked || !_worldPipeline || id != _worldPipelineId) {
        RADRAY_ERR_LOG("Cannot configure world renderer '{}' (locked='{}')", id, _worldLocked ? std::string_view{_worldPipelineId} : std::string_view{"<unlocked>"});
        return false;
    }
    return _worldPipeline->Configure(json);
}

bool Renderer::LockWorldRenderer(std::string_view id, luciora_gpu_extraction_profile& profile) {
    if (_worldLocked) {
        RADRAY_ERR_LOG("World renderer is already locked to '{}'; cannot switch to '{}'", _worldPipelineId, id);
        return false;
    }
    const auto* desc = FindWorldPipeline(id);
    if (!desc || !desc->Create) {
        RADRAY_ERR_LOG("Unknown world renderer '{}'", id);
        return false;
    }
    if (desc->Profile.struct_size != sizeof(luciora_gpu_extraction_profile)) {
        RADRAY_ERR_LOG("World renderer '{}' has invalid profile struct_size {}", id, desc->Profile.struct_size);
        return false;
    }
    const bool isTitanLayout = desc->Profile.terrain_layout == LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA;
    if (isTitanLayout &&
        (desc->Profile.canvas_mode != LUCIORA_GPU_CANVAS_LINEAR_REACTIVE ||
         desc->Profile.transparency_model != LUCIORA_GPU_TRANSPARENCY_VANILLA_ORDERED ||
         !desc->RequiresBindless || !desc->RequiresIndirectFirstInstance ||
         !desc->RequiresIndependentBlend ||
         desc->MinColorAttachments < kTitanMinColorAttachments)) {
        RADRAY_ERR_LOG("World renderer '{}' violates Titan startup contract", id);
        return false;
    }
    if (desc->MinColorAttachments > 0u && _caps.MaxColorAttachments < desc->MinColorAttachments) {
        RADRAY_WARN_LOG(
            "World renderer '{}' requires at least {} color attachments (device supports {})",
            id,
            desc->MinColorAttachments,
            _caps.MaxColorAttachments);
        return false;
    }
    if (desc->RequiresIndirectFirstInstance &&
        (!_caps.IndirectDraw || !_caps.IndirectFirstInstance || _caps.MaxDrawIndirectCount == 0u)) {
        RADRAY_WARN_LOG("World renderer '{}' requires IndirectDraw and IndirectFirstInstance, which are unavailable on this device", id);
        return false;
    }
    if (desc->RequiresBindless &&
        (!_caps.DescriptorIndexing ||
         _caps.MaxBindlessBufferDescriptors < LuisaShaderRuntime::kMaxBindlessDescriptors ||
         !_pipeline->LuisaRuntime().ValidateBindlessBufferSupport())) {
        RADRAY_WARN_LOG(
            "World renderer '{}' requires DescriptorIndexing with >= {} bindless buffer descriptors, which is unavailable on this device",
            id,
            LuisaShaderRuntime::kMaxBindlessDescriptors);
        return false;
    }
    if (desc->RequiresIndependentBlend && !_pipeline->LuisaRuntime().ValidateIndependentBlendSupport()) {
        RADRAY_WARN_LOG(
            "World renderer '{}' requires independent per-target blending, which is unavailable on this device",
            id);
        return false;
    }
    auto created = desc->Create();
    if (!created) {
        RADRAY_ERR_LOG("Failed creating world renderer '{}'", id);
        return false;
    }
    const auto actualMode = static_cast<uint32_t>(created->Mode());
    const auto actualTransparency = static_cast<uint32_t>(created->Translucency().Model);
    if (actualMode != desc->Profile.canvas_mode || actualTransparency != desc->Profile.transparency_model) {
        RADRAY_ERR_LOG(
            "World renderer '{}' violates declared startup profile (canvas={} vs {}, transparency={} vs {})",
            id,
            actualMode,
            desc->Profile.canvas_mode,
            actualTransparency,
            desc->Profile.transparency_model);
        return false;
    }
    if (!desc->RequiresBindless) {
        // Lock the graphics bindless terrain decision once at startup so fallback pipelines
        // (such as luciora:vanilla) stay deterministic across the entire session.
        (void)_pipeline->LuisaRuntime().ValidateGraphicsBindlessBufferSupport();
    }
    _worldPipelineId.assign(desc->Id.data(), desc->Id.size());
    _worldPipeline = std::move(created);
    _worldProfile = desc->Profile;
    _worldLocked = true;
    _worldPipeline->OnActivate();
    _revalidate = true;
    profile = _worldProfile;
    return true;
}
}  // namespace luciora
