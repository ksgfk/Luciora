#include "frame_session.h"
#include <algorithm>
#include <cstdio>
#include <exception>

namespace luciora {
namespace {
bool parsePacing(const luciora_pacing_desc& desc, radray::SurfacePacingConfig& out) noexcept {
    if (desc.ReflexMode > LUCIORA_REFLEX_ON_BOOST || desc.Vsync > 1 || desc.Reserved) return false;
    if (desc.ReflexMode == LUCIORA_REFLEX_DISABLED && desc.MinimumIntervalUs) return false;
    out = {
        .MaxFrameLatency = FrameSession::Slots,
        .WaitTimeoutMs = desc.WaitTimeoutMs,
        .Vsync = desc.Vsync != 0,
        .LatencyPacing = radray::SurfaceLatencyPacing::Auto,
        .LowLatency = {static_cast<radray::LowLatencyMode>(desc.ReflexMode), desc.MinimumIntervalUs},
    };
    return true;
}
}  // namespace

int32_t FrameSession::Begin(SurfaceSession& surface, const luciora_pacing_desc& pacing, uint64_t& id, uint32_t& paced) noexcept {
    radray::SurfacePacingConfig config{};
    if (_surface || !parsePacing(pacing, config)) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    bool limited{};
    const auto result = surface.Begin(config, limited);
    if (result == DeviceStatus::Ok || result == DeviceStatus::Timeout) {
        _surface = &surface;
        id = surface.Id();
        paced = limited;
    }
    return status(result);
}

int32_t FrameSession::SubmitUi(const luciora_ui_frame_desc& desc) {
    return _surface && !_frame && _packet.Snapshot(_warehouse, desc) ? LUCIORA_RUNTIME_OK : LUCIORA_RUNTIME_INVALID_ARGUMENT;
}

void FrameSession::Cancel() noexcept {
    if (_surface) _surface->Cancel();
    _surface = nullptr;
    _packet.Reset();
}

int32_t FrameSession::Submit(radray::FrameScheduler& scheduler, const luciora_present_desc* desc, luciora_present_result* out_result) noexcept {
    if (!_surface || _frame) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    struct Finish {
        FrameSession& Session;
        ~Finish() { Session.Cancel(); }
    } finish{*this};
    if (!out_result || !desc || !desc->Width || !desc->Height || (desc->Flags & ~LUCIORA_FRAME_FORCE_RECREATE) || desc->Reserved ||
        !_packet.Fits(desc->Width, desc->Height)) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    bool fallback{};
    auto acquired = _surface->Acquire(desc->Width, desc->Height, desc->Flags != 0, fallback);
    out_result->ReflexFallback = fallback;
    using Acquire = radray::SurfaceAcquireStatus;
    if (acquired.Status != Acquire::Acquired) {
        if (acquired.Status == Acquire::DeviceLost) return LUCIORA_RUNTIME_DEVICE_LOST;
        return acquired.Status == Acquire::Unsupported ? LUCIORA_RUNTIME_UNSUPPORTED : LUCIORA_RUNTIME_OK;
    }
    const auto id = _surface->Id();
    if (id) _surface->SetMarker(id, gpu::LatencyMarker::RenderSubmitStart);
    _frame = &acquired.Frame;
    _present = desc;
    const auto run = scheduler.RunFrame();
    _frame = nullptr;
    _present = nullptr;
    if (id) _surface->SetMarker(id, gpu::LatencyMarker::RenderSubmitEnd);
    if (run == radray::FrameRunResult::DeviceLost) return LUCIORA_RUNTIME_DEVICE_LOST;
    if (_warehouse.GraphFailed) return LUCIORA_RUNTIME_ERROR;
    if (run == radray::FrameRunResult::Skipped) return LUCIORA_RUNTIME_OK;
    const auto status = _surface->Present(std::move(acquired.Frame));
    out_result->Presented = status == radray::SurfacePresentStatus::Presented;
    return status == radray::SurfacePresentStatus::DeviceLost ? LUCIORA_RUNTIME_DEVICE_LOST : LUCIORA_RUNTIME_OK;
}

bool FrameSession::SubmitFrame(radray::FrameSlot& slot, radray::RDGSubmitPlan& plan) noexcept {
    // Register the presenter's shared fence on the slot before it can recycle command buffers.
    const auto signal = slot.ReserveCompletionSignal();
    if (!signal) return false;
    plan.AddSignalFence(signal->Target, signal->Value);
    return plan.Submit(slot.GetQueue());
}
void FrameSession::SetupGraph(radray::RDGBuilder& graph, radray::FrameSlot&) noexcept {
    try {
        _warehouse.RecordPendingUploads(graph);
        if (_frame && _frame->HasImage() && !_ui.Render(graph, _warehouse, _frame->ImportToGraph(graph), *_present, _packet)) _warehouse.GraphFailed = true;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "Luciora graph setup: %s\n", error.what());
        _warehouse.GraphFailed = true;
    }
}
void FrameSession::OnFramePrepared(radray::FrameSlot& slot) noexcept {
    const auto usage = GetUploadPageUsage(slot);
    auto& stats = _warehouse.Stats;
    stats.PeakStagingBytes = std::max(stats.PeakStagingBytes, usage.StagingUsed);
    stats.PeakStagingCapacity = std::max(stats.PeakStagingCapacity, usage.StagingCapacity);
}
}  // namespace luciora
