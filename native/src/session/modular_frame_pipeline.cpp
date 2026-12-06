#include <raynium/session/modular_frame_pipeline.h>

#include <algorithm>
#include <chrono>
#include <span>
#include <utility>

#include <radray/logger.h>
#include <radray/profiler.h>
#include <radray/types.h>
#include <raynium/abi/exception.h>
#include <raynium/graph/frame_upload.h>

namespace raynium {
uint64_t ModularFramePipeline::QueueEndNs() const noexcept { return _queueEndNs; }

uint64_t ModularFramePipeline::GraphStartNs() const noexcept { return _graphStartNs; }

ModularFramePipeline::ModularFramePipeline(
    radray::DeviceContext& device,
    radray::unique_ptr<SrpShaderLibrary> shaders,
    radray::unique_ptr<MeshPassResources> resources,
    radray::unique_ptr<MeshPassResources> urpResources,
    bool indirect)
    : RenderGraphFramePipeline(device, 2, 8u << 20),
      _shaders(std::move(shaders)),
      _resources(std::move(resources)),
      _urpResources(std::move(urpResources)),
      _indirect(indirect) {}

bool ModularFramePipeline::UsesIndirect() const noexcept {
    return _indirect;
}

SrpShaderLibrary& ModularFramePipeline::ShaderLibrary() noexcept {
    return *_shaders;
}

MeshPassResources& ModularFramePipeline::Resources() noexcept {
    if (_worldRenderers.UsesUrp() && _urpResources) return *_urpResources;
    return *_resources;
}

TapeCompiler& ModularFramePipeline::BeginTape(radray::FrameSlot& slot) {
    auto& resources = _slots[slot.GetIndex()];
    if (!resources.Tape)
        resources.Tape = radray::make_unique<TapeCompiler>(slot);
    else if (resources.TapeDirty)
        resources.Tape->Reset();
    resources.TapeDirty = true;
    return *resources.Tape;
}

void ModularFramePipeline::SetTape(BatchEnvelope& input, FrameTapePlan& tape, radray::SurfaceFrame& surface, const std::function<void()>& consumed, uint64_t latencyId) noexcept {
    _latencyId = latencyId;
    _pending = &input;
    _tape = &tape;
    _surface = &surface;
    _consumed = &consumed;
}

void ModularFramePipeline::OnFramePrepared(radray::FrameSlot&) noexcept {
    // RDG has copied borrowed uploads and released their sources. Record uses slot-owned data.
    (*_consumed)();
}

void ModularFramePipeline::ClearInput() noexcept {
    _surface = nullptr;
    _consumed = nullptr;
    _pending = nullptr;
    _tape = nullptr;
}

uint64_t ModularFramePipeline::SubmittedSequence() const noexcept {
    return _submitted;
}

bool ModularFramePipeline::CompileTape(
    radray::FrameSlot& slot,
    TapeCompiler& compiler,
    const rn_batch_desc& batch,
    rn_renderer* owner,
    const StaticGeometryRegistry& meshes,
    const TerrainResidency& terrain) {
    auto& resources = _slots[slot.GetIndex()];
    return compiler.Compile(
        batch,
        owner,
        *_shaders,
        _worldRenderers.Active(),
        meshes,
        terrain,
        resources.Readbacks,
        resources.Timestamps);
}

radray::gpu::FenceStatus ModularFramePipeline::WaitFence(uint64_t sequence, uint64_t timeoutNs) noexcept {
    return _submissionFence.load(std::memory_order_acquire)->WaitForStatus(sequence, timeoutNs);
}

uint64_t ModularFramePipeline::SampleFence() const noexcept {
    auto* fence = _submissionFence.load(std::memory_order_acquire);
    return fence ? fence->GetCompletedValue() : 0;
}

bool ModularFramePipeline::Create(
    radray::DeviceContext& device,
    const radray::shared_ptr<SrpPackSource>& defaults,
    bool indirect,
    radray::unique_ptr<ModularFramePipeline>& out) {
    RADRAY_PROFILE_SCOPE_N("Raynium.Pipeline.Create");
    if (out) RADRAY_ABORT("Frame pipeline output occupied");
    auto& d = device.GetDevice();
    auto library = radray::make_unique<SrpShaderLibrary>(device);
    radray::unique_ptr<MeshPassResources> resources;
    radray::unique_ptr<MeshPassResources> urpResources;
    {
        if (!library->LoadDefaults(defaults)) return false;
        const auto* terrain = library->Builtin("raynium:terrain");
        const auto* outputMaterial = library->Builtin("raynium:output");
        const auto* pass = outputMaterial ? outputMaterial->Find("raynium:immediate", 0) : nullptr;
        if (!pass || !OutputPassResources::Accepts(pass->Shader.Get()->GetFamilyDesc(), true) || !terrain ||
            !MeshPassResources::Create(d, *library, *terrain, resources)) {
            RADRAY_ERR_LOG("Default SRP pack lacks a usable output or resident terrain interface");
            return false;
        }
        if (terrain->Find("raynium:urp_forward", 1) &&
            !MeshPassResources::Create(d, *library, *terrain, urpResources, "raynium:urp_forward")) {
            RADRAY_ERR_LOG("Default SRP pack has an invalid URP terrain interface");
            return false;
        }
    }
    out = radray::unique_ptr<ModularFramePipeline>(new ModularFramePipeline(
        device, std::move(library), std::move(resources), std::move(urpResources), indirect));
    return true;
}

bool ModularFramePipeline::HasInFlightReadbacks(uint64_t sequence) const noexcept {
    return std::ranges::any_of(_slots, [sequence](const auto& slot) {
        return slot.Timestamps.Sequence() == sequence || slot.Readbacks.Sequence() == sequence;
    });
}

bool ModularFramePipeline::Collect(
    uint64_t sequence,
    radray::vector<HostBufferWrite>& writes,
    radray::vector<PublishedTimestamp>& timestamps) {
    for (auto& slot : _slots) {
        if (!slot.Timestamps.Collect(sequence, timestamps) || !slot.Readbacks.Collect(sequence, writes)) return false;
    }
    return true;
}

void ModularFramePipeline::Finish(radray::gpu::Device& device) {
    while (_submitted && !device.IsDeviceLost() && WaitFence(_submitted, 1'000'000'000ull) == radray::gpu::FenceStatus::Timeout) {
    }
}

namespace {
uint64_t ClockNs() noexcept {
    return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
}  // namespace

void ModularFramePipeline::ExtractFrameData(radray::FrameSlot&) noexcept {
    if (_measure) _graphStartNs = ClockNs();
}

void ModularFramePipeline::SetupGraph(radray::RDGBuilder& graph, radray::FrameSlot& slot) noexcept {
    auto& resources = _slots[slot.GetIndex()];
    resources.Timestamps.Reset(graph);
    const auto& limits = slot.GetDevice().GetCapabilities().Limits;
    FrameTextureImports imports{graph, slot, limits};
    _pending->Resources.AddUploads(graph, imports, _pending->Shadows);
    const auto backBuffer = _surface->HasImage() ? _surface->ImportToGraph(graph) : radray::RDGTextureHandle{};
    _tape->Replay(graph, imports, *_shaders, resources.Timestamps, resources.Readbacks, backBuffer);
    resources.Timestamps.Resolve(graph);
}

bool ModularFramePipeline::SubmitFrame(radray::FrameSlot& slot, radray::RDGSubmitPlan& plan) noexcept {
    const auto signal = slot.ReserveCompletionSignal();
    if (!signal) return false;
    if (_latencyId) plan.SetLatencyFrameId(_latencyId);
    plan.AddSignalFence(signal->Target, signal->Value);
    {
        RADRAY_PROFILE_SCOPE_N("Raynium.Frame.QueueSubmit");
        if (!slot.GetQueue().Submit(plan.Build())) return false;
    }
    if (!_submitted) _submissionFence.store(signal->Target, std::memory_order_release);
    _submitted = signal->Value;
    _slots[slot.GetIndex()].Timestamps.Submitted(_submitted);
    _slots[slot.GetIndex()].Readbacks.Submitted(_submitted);
    for (size_t i = 0; i < _slots.size(); ++i) {
        if (i != slot.GetIndex()) _slots[i].Readbacks.TrimIdle();
    }
    if (_measure) _queueEndNs = ClockNs();
    return true;
}

void ModularFramePipeline::Wait(radray::FrameSlot& slot) noexcept {
    slot.WaitCompletion();
}

void ModularFramePipeline::MeasureBatch(radray::FrameSlot& slot, bool enabled, uint64_t packet) {
    _measure = enabled;
    SetGpuProfiling(slot, enabled ? radray::RDGGpuProfilingMode::FrameOnly : radray::RDGGpuProfilingMode::Off, packet);
}

void ModularFramePipeline::RecordTelemetry(rn_batch_telemetry report, uint64_t latencyId, const radray::SurfacePacer& pacer) {
    // The worker records CPU data before BeginFrame or WaitIdle can retire this slot.
    _inFlightTelemetry.push_back({report, latencyId, pacer, false});
}

void ModularFramePipeline::OnFrameSlotRetired(radray::FrameSlot& slot, const radray::RDGGpuTimingSnapshot& snapshot) noexcept {
    auto& resources = _slots[slot.GetIndex()];
    if (resources.Tape && resources.TapeDirty) {
        resources.Tape->Reset();
        resources.TapeDirty = false;
    }
    for (auto& item : _inFlightTelemetry) {
        if (item.Report.sequence != snapshot.UserSequence) continue;
        if (snapshot.Status == radray::RDGGpuTimingStatus::Valid) {
            item.Report.gpu_ns = snapshot.TotalNanoseconds;
            item.Report.flags |= RN_TELEMETRY_HAS_GPU_NS;
        }
        item.Retired = true;
        ResolveRetiredTelemetry(false);
        return;
    }
}

void ModularFramePipeline::ResolveRetiredTelemetry(bool flush) noexcept {
    // Driver timestamps can arrive several presents after the GPU fence. Preserve submission order
    // and leave room in the driver's 64-frame history for late reports.
    constexpr size_t kRetryWindow = 32;
    while (!_inFlightTelemetry.empty() && _inFlightTelemetry.front().Retired) {
        auto& item = _inFlightTelemetry.front();
        if (item.LatencyId) {
            const auto timing = item.Pacer.QueryTiming(item.LatencyId);
            if (timing && timing->InputSampleTimeUs && timing->GpuRenderEndTimeUs >= timing->InputSampleTimeUs &&
                timing->OsRenderQueueStartTimeUs && timing->OsRenderQueueEndTimeUs >= timing->OsRenderQueueStartTimeUs) {
                item.Report.driver_render_queue_ns = (timing->OsRenderQueueEndTimeUs - timing->OsRenderQueueStartTimeUs) * 1000;
                item.Report.driver_pc_latency_ns = (timing->GpuRenderEndTimeUs - timing->InputSampleTimeUs) * 1000;
                item.Report.flags |= RN_TELEMETRY_HAS_DRIVER_LATENCY;
            } else if (!flush && _inFlightTelemetry.size() < kRetryWindow && item.Pacer.IsLowLatencyActive()) {
                break;
            }
        }
        _readyTelemetry.push_back(item.Report);
        _inFlightTelemetry.pop_front();
    }
}

bool ModularFramePipeline::PopTelemetry(rn_batch_telemetry& report) {
    if (_readyTelemetry.empty()) return false;
    report = _readyTelemetry.front();
    _readyTelemetry.pop_front();
    return true;
}

WorldRendererRegistry& ModularFramePipeline::WorldRenderers() noexcept { return _worldRenderers; }
}  // namespace raynium
