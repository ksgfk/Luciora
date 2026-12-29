#include "session/modular_frame_pipeline.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <string_view>
#include <span>
#include <utility>

#include <radray/logger.h>
#include <radray/profiler.h>
#include <radray/types.h>
#include "abi/exception.h"
#include "graph/frame_upload.h"
#include "platform/capture_probe.h"

namespace luciora {
uint64_t ModularFramePipeline::QueueEndNs() const noexcept { return _queueEndNs; }

uint64_t ModularFramePipeline::GraphStartNs() const noexcept { return _graphStartNs; }

ModularFramePipeline::ModularFramePipeline(
    radray::DeviceContext& device,
    radray::unique_ptr<RhiPipelineLibrary> shaders,
    radray::unique_ptr<LuisaShaderRuntime> luisa)
    : RenderGraphFramePipeline(device, 2, 8u << 20),
      _shaders(std::move(shaders)),
      _luisa(std::move(luisa)) {}

RhiPipelineLibrary& ModularFramePipeline::ShaderLibrary() noexcept {
    return *_shaders;
}

LuisaShaderRuntime& ModularFramePipeline::LuisaRuntime() noexcept {
    return *_luisa;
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
    _pendingTerrainIndices = {};
    _hasPendingTerrainIndices = false;
    if (_tape && _tape->Pipeline) {
        _tape->Pipeline->RollbackFrameState();
    }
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
    const luciora_gpu_batch_desc& batch,
    luciora_gpu_renderer* owner,
    const StaticGeometryRegistry& meshes,
    VisibleScene& terrain) {
    auto& resources = _slots[slot.GetIndex()];
    return compiler.Compile(
        batch,
        owner,
        *_luisa,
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
    const DeviceCaps& caps,
    std::string_view cacheDir,
    radray::unique_ptr<ModularFramePipeline>& out) {
    RADRAY_PROFILE_SCOPE_N("Luciora.Pipeline.Create");
    if (out) RADRAY_ABORT("Frame pipeline output occupied");
    auto library = radray::make_unique<RhiPipelineLibrary>(device, caps);
    auto luisa = LuisaShaderRuntime::Create(device, caps, cacheDir);
    if (!luisa) {
        RADRAY_ERR_LOG("Failed creating Luisa shader runtime");
        return false;
    }
    out = radray::unique_ptr<ModularFramePipeline>(new ModularFramePipeline(
        device, std::move(library), std::move(luisa)));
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
    bool transitioned = false;
    const auto disableReason = platform::RefreshCaptureProbeIfEnabled(&transitioned);
    if (transitioned) {
        RADRAY_INFO_LOG("GPU upload heap disabled at runtime ({}); falling back to HostUpload/HostOnly",
                        platform::GpuUploadDisableReasonName(disableReason));
    }
    auto& resources = _slots[slot.GetIndex()];
    resources.Timestamps.Reset(graph);
    FrameTextureImports imports{graph, slot, _luisa->Caps()};
    _pending->Resources.AddUploads(graph, imports, _pending->Shadows);
    const auto backBuffer = _surface->HasImage() ? _surface->ImportToGraph(graph) : radray::RDGTextureHandle{};
    _pendingTerrainIndices = _terrainIndices;
    _hasPendingTerrainIndices = true;
    _recorded = _tape->Replay(graph, imports, *_luisa, resources.Timestamps, resources.Readbacks, backBuffer, _pendingTerrainIndices);
    if (!_recorded) {
        _pendingTerrainIndices = {};
        _hasPendingTerrainIndices = false;
        if (_tape->Pipeline) {
            _tape->Pipeline->RollbackFrameState();
        }
    }
    resources.Timestamps.Resolve(graph);
}

bool ModularFramePipeline::SubmitFrame(radray::FrameSlot& slot, radray::RDGSubmitPlan& plan) noexcept {
    const auto rollback = [&]() noexcept {
        _pendingTerrainIndices = {};
        _hasPendingTerrainIndices = false;
        if (_tape && _tape->Pipeline) {
            _tape->Pipeline->RollbackFrameState();
        }
    };
    if (!_recorded) {
        rollback();
        return false;
    }
    const auto signal = slot.ReserveCompletionSignal();
    if (!signal) {
        rollback();
        return false;
    }
    if (_latencyId) plan.SetLatencyFrameId(_latencyId);
    plan.AddSignalFence(signal->Target, signal->Value);
    {
        RADRAY_PROFILE_SCOPE_N("Luciora.Frame.QueueSubmit");
        if (!plan.Submit(slot.GetQueue())) {
            rollback();
            return false;
        }
    }
    if (_hasPendingTerrainIndices) {
        _terrainIndices = std::move(_pendingTerrainIndices);
        _hasPendingTerrainIndices = false;
    }
    if (_tape && _tape->Pipeline) {
        _tape->Pipeline->CommitFrameState();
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
    SetGpuProfiling(slot, enabled ? radray::RDGGpuProfilingMode::FrameAndPasses : radray::RDGGpuProfilingMode::Off, packet);
}

void ModularFramePipeline::RecordTelemetry(luciora_gpu_batch_telemetry report, uint64_t latencyId, const radray::SurfacePacer& pacer) {
    // The worker records CPU data before BeginFrame or WaitIdle can retire this slot.
    if (_terrainIndices) {
        const auto bytes = _terrainIndices->GetDesc().Size;
        report.metrics.index_capacity += bytes;
        report.metrics.geometry_allocated += bytes;
    }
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
            for (const auto& pass : snapshot.Passes) {
                auto& report = item.Report;
                const std::string_view name{pass.Name.data(), pass.Name.size()};
                auto timings = std::span{report.passes}.first(report.pass_count);
                const auto match = std::ranges::find_if(timings, [&](const auto& entry) { return name == entry.name; });
                if (match != timings.end()) {
                    match->gpu_ns += pass.Nanoseconds;
                } else {
                    if (report.pass_count == LUCIORA_GPU_PASS_CAPACITY || name.empty() || name.size() >= sizeof(luciora_gpu_pass_timing::name)) {
                        report.flags |= LUCIORA_GPU_TELEMETRY_PASS_OVERFLOW;
                        continue;
                    }
                    auto& timing = report.passes[report.pass_count++];
                    timing.gpu_ns = pass.Nanoseconds;
                    std::memcpy(timing.name, name.data(), name.size());
                    timing.name[name.size()] = 0;
                }
            }
#ifdef RADRAY_ENABLE_PROFILER
            // Tracy retains plot names past retirement of the timing snapshot.
            static thread_local radray::set<radray::string> names;
            for (const auto& pass : snapshot.Passes) {
                RADRAY_PROFILE_PLOT(names.emplace(pass.Name).first->c_str(), double(pass.Nanoseconds));
            }
#endif
            item.Report.flags |= LUCIORA_GPU_TELEMETRY_HAS_GPU_NS;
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
                item.Report.flags |= LUCIORA_GPU_TELEMETRY_HAS_DRIVER_LATENCY;
            } else if (!flush && _inFlightTelemetry.size() < kRetryWindow && item.Pacer.IsLowLatencyActive()) {
                break;
            }
        }
        _readyTelemetry.push_back(item.Report);
        _inFlightTelemetry.pop_front();
    }
}

bool ModularFramePipeline::PopTelemetry(luciora_gpu_batch_telemetry& report) {
    if (_readyTelemetry.empty()) return false;
    report = _readyTelemetry.front();
    _readyTelemetry.pop_front();
    return true;
}

}  // namespace luciora
