#include <raynium/session/modular_frame_pipeline.h>

#include <algorithm>
#include <chrono>
#include <span>
#include <utility>

#include <radray/logger.h>
#include <radray/profiler.h>
#include <radray/types.h>
#include <raynium/abi/exception.h>
#include <raynium/session/frame_upload.h>

namespace raynium {
ModularFramePipeline::ModularFramePipeline(
    radray::DeviceContext& device,
    radray::unique_ptr<SrpShaderLibrary> shaders,
    radray::unique_ptr<MeshPassResources> resources,
    radray::unique_ptr<MeshPassResources> urpResources,
    radray::unique_ptr<radray::gpu::Fence> completion,
    bool indirect)
    : RenderGraphFramePipeline(device, 2, 8u << 20),
      _shaders(std::move(shaders)),
      _resources(std::move(resources)),
      _urpResources(std::move(urpResources)),
      _completion(std::move(completion)),
      _readback(device.GetDevice(), 4096),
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

void ModularFramePipeline::SetTape(const TerrainFrame& input, FrameTapePlan& tape, bool hasCaptures) noexcept {
    _pending = &input;
    _tape = &tape;
    _hasCaptures = hasCaptures;
}

void ModularFramePipeline::SetPresentation(radray::SurfacePresenter* presenter, bool offscreen) noexcept {
    _presenter = presenter;
    _offscreen = offscreen;
    _drainPresentQueue = presenter && !offscreen;
}

bool ModularFramePipeline::HasOffscreenWork() const noexcept { return _offscreen; }

void ModularFramePipeline::ClearInput() noexcept {
    _captureLock = {};
    _presenter = nullptr;
    _drainPresentQueue = false;
    _pending = nullptr;
    _tape = nullptr;
    _hasCaptures = false;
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
        [this](uint64_t id, uint32_t width, uint32_t height) { return ReserveCapture(id, width, height); },
        resources.Timestamps);
}

radray::gpu::FenceStatus ModularFramePipeline::WaitFence(uint64_t sequence, uint64_t timeoutNs) noexcept {
    return _completion->WaitForStatus(sequence, timeoutNs);
}

uint64_t ModularFramePipeline::SampleFence() const noexcept {
    return _completion->GetCompletedValue();
}

bool ModularFramePipeline::Create(
    radray::DeviceContext& device,
    const radray::shared_ptr<const SrpPackSource>& defaults,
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
        if (!pass || !OutputPassResources::Accepts(pass->Shader.Get()->GetFamilyDesc()) || !terrain ||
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
    auto completion = d.CreateFence().Release();
    if (!completion) {
        RADRAY_ERR_LOG("Cannot create terrain completion fence");
        return false;
    }
    out = radray::unique_ptr<ModularFramePipeline>(new ModularFramePipeline(
        device, std::move(library), std::move(resources), std::move(urpResources), std::move(completion), indirect));
    return true;
}

bool ModularFramePipeline::HasInFlightReadbacks(uint64_t sequence) const noexcept {
    return std::ranges::any_of(_slots, [sequence](const auto& slot) { return slot.Readbacks.Sequence() == sequence; });
}

bool ModularFramePipeline::RegisterCaptures(std::span<const uint64_t> ids, uint64_t sequence) {
    if (ids.empty()) return true;
    std::lock_guard lock(_readbackMutex);
    if (ids.size() > 4096 || _readback.GetActiveRequestCount() + _unreservedCaptures.size() > 4096 - ids.size()) return false;
    size_t inserted = 0;
    for (auto id : ids) {
        if (!id || _readback.HasRequest(id) || !_unreservedCaptures.emplace(id, sequence).second) {
            for (size_t i = 0; i < inserted; ++i) _unreservedCaptures.erase(ids[i]);
            return false;
        }
        ++inserted;
    }
    return true;
}

bool ModularFramePipeline::ReserveCapture(uint64_t id, uint32_t width, uint32_t height) {
    std::lock_guard lock(_readbackMutex);
    auto it = _unreservedCaptures.find(id);
    if (it == _unreservedCaptures.end()) return false;
    if (!_readback.ReserveTexture(id, {width, height, radray::gpu::TextureFormat::RGBA8_UNORM, 1})) return false;
    _unreservedCaptures.erase(it);
    return true;
}

void ModularFramePipeline::CancelUnsubmittedCaptures(std::span<const uint64_t> ids) noexcept {
    std::lock_guard lock(_readbackMutex);
    for (auto id : ids) _unreservedCaptures.erase(id);
    _readback.CancelUnsubmitted();
}

bool ModularFramePipeline::PollCapture(uint64_t id, uint64_t completed, bool open, rn_capture_info& info, void* dst, uint64_t capacity) {
    std::lock_guard lock(_readbackMutex);
    if (_unreservedCaptures.contains(id)) {
        info = {};
        info.struct_size = sizeof(info);
        return open;
    }
    radray::ReadbackResultInfo result{};
    const auto status = _readback.Poll(id, completed, result, static_cast<radray::byte*>(dst), capacity);
    if (status == radray::ReadbackStatus::Ready) {
        info = {sizeof(info), 1, result.Texture.Width, result.Texture.Height, result.PackedByteSize, uint32_t(result.PackedRowPitch), 0};
        return true;
    }
    if (status == radray::ReadbackStatus::Pending) {
        info = {};
        info.struct_size = sizeof(info);
        return open;
    }
    return false;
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
    _pending->Uploads->AddUploads(graph, imports, _pending->ShadowWrites);
    if (_hasCaptures) _captureLock = std::unique_lock(_readbackMutex);
    const auto backBuffer = _presenter && _presenter->HasAcquiredFrame() ? _presenter->ImportBackBuffer(graph) : radray::RDGTextureHandle{};
    _tape->Replay(graph, imports, _readback, *_shaders, resources.Timestamps, resources.Readbacks, backBuffer);
    resources.Timestamps.Resolve(graph);
}

bool ModularFramePipeline::SubmitFrame(radray::FrameSlot& slot, radray::RDGSubmitPlan& plan) noexcept {
    if (_submitted >= UINT64_MAX - 1) RADRAY_ABORT("Submission sequence exhausted");
    const auto next = _submitted + 1;
    plan.AddSignalFence(_completion.get(), next);
    {
        RADRAY_PROFILE_SCOPE_N("Raynium.Frame.QueueSubmit");
        if (!slot.GetQueue().Submit(plan.Build())) return false;
    }
    _submitted = next;
    _inFlight[slot.GetIndex()] = next;
    if (_hasCaptures) _readback.MarkSubmitted(_submitted);
    _captureLock = {};
    _slots[slot.GetIndex()].Timestamps.Submitted(_submitted);
    _slots[slot.GetIndex()].Readbacks.Submitted(_submitted);
    if (_measure) _queueEndNs = ClockNs();
    return true;
}

void ModularFramePipeline::Wait(radray::FrameSlot& slot) noexcept {
    auto& sequence = _inFlight[slot.GetIndex()];
    if (!sequence) return;
    // The current slot was already begun before SetPresentation. A slot wait here is
    // the scheduler draining for replacement; DXGI may queue work after the RDG fence.
    if (std::exchange(_drainPresentQueue, false) && slot.GetDevice().GetBackend() == radray::gpu::GpuBackend::D3D12)
        slot.GetQueue().Wait();
    else
        _completion->Wait(sequence);
    sequence = 0;
}

void ModularFramePipeline::MeasureBatch(radray::FrameSlot& slot, bool enabled, uint64_t packet) {
    _measure = enabled;
    SetGpuProfiling(slot, enabled ? radray::RDGGpuProfilingMode::FrameOnly : radray::RDGGpuProfilingMode::Off, packet);
}

void ModularFramePipeline::RecordTelemetry(rn_batch_telemetry report) {
    // The worker records CPU data before BeginFrame or WaitIdle can retire this slot.
    _inFlightTelemetry.push_back({report, false});
}

void ModularFramePipeline::OnFrameSlotRetired(radray::FrameSlot&, const radray::RDGGpuTimingSnapshot& snapshot) noexcept {
    for (auto& item : _inFlightTelemetry) {
        if (item.Report.sequence != snapshot.UserSequence) continue;
        if (snapshot.Status == radray::RDGGpuTimingStatus::Valid) {
            item.Report.gpu_ns = snapshot.TotalNanoseconds;
            item.Report.flags = RN_TELEMETRY_HAS_GPU_NS;
        }
        item.Retired = true;
        break;
    }
    while (!_inFlightTelemetry.empty() && _inFlightTelemetry.front().Retired) {
        _readyTelemetry.push_back(_inFlightTelemetry.front().Report);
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
