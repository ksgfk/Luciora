#include <luciora/session/submission_tracker.h>

#include <algorithm>
#include <chrono>
#include <limits>
#include <utility>

#include <radray/logger.h>
#include <radray/profiler.h>

namespace luciora {
SubmissionTracker::SubmissionTracker(luciora_gpu_renderer* owner, RenderChannel& session, Renderer& renderer)
    : _owner(owner), _session(session), _renderer(renderer) {
    _session.SetIdlePoll([this] {
        if (!_pendingReads) return false;
        RADRAY_PROFILE_SCOPE_N("Luciora.Worker.IdleReadbacks");
        return Collect() && _pendingReads;
    });
}

SubmissionTracker::~SubmissionTracker() { _session.SetIdlePoll({}); }
uint64_t SubmissionTracker::Completed() const noexcept { return _completed.load(); }
uint64_t SubmissionTracker::Enqueued() const noexcept { return _enqueued; }

void SubmissionTracker::MarkLatency(uint64_t frameId, radray::gpu::LatencyMarker marker) {
    _renderer.GetPacer().SetMarker(frameId, marker);
}

bool SubmissionTracker::WaitPacing(const luciora_gpu_surface_state& state, uint64_t timeoutNs, luciora_gpu_pacing_result& result) {
    result.frame_id = ++_nextLatencyFrame;
    const auto request = SurfaceRequest(state);
    if (!(state.flags & LUCIORA_GPU_SURFACE_STATE_VISIBLE) || !state.width || !state.height ||
        request.LatencyPacing == radray::SurfaceLatencyPacing::Disabled ||
        (request.LatencyPacing == radray::SurfaceLatencyPacing::Auto && !request.Vsync)) return Open();
    const auto start = std::chrono::steady_clock::now();
    const auto timeout = static_cast<int64_t>(std::min<uint64_t>(timeoutNs, std::numeric_limits<int64_t>::max()));
    if (!_session.WaitUntil([&] { return _session.HasCapacity() || !Open(); }, timeout)) return Open();
    if (!Open()) return false;
    const auto pacer = _renderer.GetPacer();
    if (!pacer) return true;
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
    const auto ms = static_cast<uint64_t>(std::max<int64_t>(0, timeout - elapsed)) / 1'000'000;
    bool slept{};
    const auto status = pacer.Wait({.MaxFrameLatency = request.MaxFrameLatency, .WaitTimeoutMs = ms, .Vsync = request.Vsync, .AllowTearing = request.AllowTearing, .LatencyPacing = request.LatencyPacing, .MinimumIntervalUs = state.minimum_interval_us, .LatencyFrameId = result.frame_id}, slept);
    if (slept) result.flags |= LUCIORA_GPU_PACING_REFLEX_SLEPT;
    if (state.flags & (LUCIORA_GPU_SURFACE_STATE_REFLEX | LUCIORA_GPU_SURFACE_STATE_REFLEX_BOOST)) pacer.SetMarker(result.frame_id, radray::gpu::LatencyMarker::SimulationStart);
    return status != radray::SurfacePacingStatus::DeviceLost && status != radray::SurfacePacingStatus::Unsupported;
}

bool SubmissionTracker::Open() {
    return !_flags.load(std::memory_order_acquire);
}

void SubmissionTracker::Snapshot(luciora_gpu_wait_result& out) {
    out.flags = _flags.load();
    if (out.flags && _consumed.load() < _enqueued)
        _session.WaitUntil([this] { return _consumed.load() == _enqueued; });
    out.completed_sequence = _completed.load();
    out.submitted_sequence = _submitted.load();
    out.consumed_sequence = _consumed.load();
    out.presented_frames = _presented.load();
    out.reserved = 0;
    if (_hasWrites.load(std::memory_order_acquire)) {
        std::lock_guard lock(_publishMutex);
        while (!_writes.empty() && _writes.front().Sequence <= out.completed_sequence) {
            for (const auto& write : _writes.front().Writes) ApplyHostBufferWrite(write);
            _writes.pop_front();
        }
        _hasWrites.store(!_writes.empty());
    }
}

// Caller holds _progressMutex. A span includes every following packet that issued no GPU work.
void SubmissionTracker::RetireReady(uint64_t done) {
    while (_spanCount && !_spans[0].Readback && _spans[0].Ticket <= done) {
        _completed.store(_spans[0].LastPacket, std::memory_order_release);
        _spans[0] = _spans[1];
        --_spanCount;
    }
}

void SubmissionTracker::Advance(uint64_t done) {
    std::lock_guard lock(_progressMutex);
    done = std::min(done, _submittedGpuTicket);
    if (done > _completedGpuTicket.load()) _completedGpuTicket.store(done);
    RetireReady(done);
}

void SubmissionTracker::SettleDeviceLoss() {
    if (_renderer.Runtime().GetDevice().IsDeviceLost() && Open()) {
        _session.Barrier([this] { return Collect(true); });
    }
}

void SubmissionTracker::SampleProgress() {
    if (!Open()) return;
    if (_session.IsInline() && _pendingReads) {
        Collect();
        return;
    }
    const auto done = _renderer.Pipeline().SampleFence();
    if (_renderer.Runtime().GetDevice().IsDeviceLost()) {
        SettleDeviceLoss();
        return;
    }
    Advance(done);
}

bool SubmissionTracker::FailInput(luciora_gpu_submit_result& out) {
    RADRAY_ERR_LOG("Invalid frame submission");
    _session.Barrier([this] { return Collect(true); });
    Snapshot(out.progress);
    return false;
}

void SubmissionTracker::Consume(BatchEnvelope& envelope) {
    bool released = false;
    const auto consume = [&]() {
        if (released) return;
        released = true;
        _consumed.store(envelope.Sequence, std::memory_order_release);
        _session.ReleaseCapacity();
    };
    if (!Open()) {
        consume();
        return;
    }
    RADRAY_PROFILE_SCOPE_N("Luciora.Worker.Frame");
    FrameExecution frame{};
    const auto seq = envelope.Sequence;
    const bool ok = _renderer.SubmitFrame(_owner, envelope, frame, [this] { return OnSlotAvailable(); }, consume);
    consume();
    envelope.Batch = {};
    if (ok || frame.Sequence) {
        const bool reads = frame.Sequence && _renderer.Pipeline().HasInFlightReadbacks(frame.Sequence);
        std::lock_guard lock(_progressMutex);
        if (frame.Sequence) {
            if (_spanCount == _spans.size()) RADRAY_ABORT("Unretired GPU ticket at slot reuse");
            _submittedGpuTicket = frame.Sequence;
            _spans[_spanCount++] = {frame.Sequence, seq, seq, reads};
            if (reads) ++_pendingReads;
        } else if (_spanCount) {
            _spans[_spanCount - 1].LastPacket = seq;
        }
        _submitted.store(seq);
        if (!_spanCount)
            _completed.store(seq);
        else
            RetireReady(_completedGpuTicket.load());
        if (frame.Presented) ++_presented;
    }
    _session.NotifyProgress();
    if (!ok) Collect(true);
}

bool SubmissionTracker::Wait(uint64_t sequence, int64_t timeout, luciora_gpu_wait_result& out) {
    const auto start = std::chrono::steady_clock::now();
    auto remaining = [&]() -> int64_t {
        if (timeout < 0) return -1;
        const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
        return std::max<int64_t>(0, timeout - elapsed);
    };
    SampleProgress();
    if (sequence > _enqueued) {
        Snapshot(out);
        return false;
    }
    if (timeout && Open() && sequence > _submitted.load()) {
        RADRAY_PROFILE_SCOPE_N("Luciora.Frontend.WaitForSubmission");
        _session.WaitUntil([&] { return !Open() || sequence <= _submitted.load(); }, remaining());
    }
    while (timeout && Open() && sequence > _completed.load() && sequence <= _submitted.load()) {
        const auto left = remaining();
        if (!left) break;
        constexpr uint64_t kSliceNs = 2'000'000;
        RADRAY_PROFILE_SCOPE_N("Luciora.Frontend.WaitForGpu");
        uint64_t ticket{};
        {
            std::lock_guard lock(_progressMutex);
            for (size_t i = 0; i < _spanCount; ++i) {
                if (sequence <= _spans[i].LastPacket) {
                    ticket = _spans[i].Ticket;
                    break;
                }
            }
        }
        if (!ticket) break;
        const auto status = _renderer.Pipeline().WaitFence(ticket, left < 0 ? kSliceNs : std::min<uint64_t>(left, kSliceNs));
        if (status == radray::gpu::FenceStatus::DeviceLost) {
            SettleDeviceLoss();
            break;
        }
        if (status == radray::gpu::FenceStatus::Completed) {
            if (_session.IsInline())
                Collect();
            else {
                Advance(ticket);
                if (sequence > _completed.load()) _session.WakeWorker();
            }
            _session.WaitUntil([&] { return !Open() || sequence <= _completed.load(); }, remaining());
            break;
        }
        _session.PumpSentMessages();
    }
    Snapshot(out);
    return !out.flags;
}

bool SubmissionTracker::Flush(luciora_gpu_wait_result& out) {
    _session.Barrier([&] {
        if (Open()) {
            _renderer.Finish();
            _renderer.Runtime().GetQueue().Wait();
            Collect(_renderer.IsTerminal());
        }
        return true;
    });
    Snapshot(out);
    return !out.flags && out.completed_sequence == _enqueued;
}

bool SubmissionTracker::Collect(bool terminal) {
    if (!Open()) return false;
    auto& pipe = _renderer.Pipeline();
    auto& device = _renderer.Runtime().GetDevice();
    const auto done = pipe.SampleFence();
    {
        std::lock_guard progress(_progressMutex);
        if (!device.IsDeviceLost()) {
            const auto published = std::min(done, _submittedGpuTicket);
            if (published > _completedGpuTicket.load()) _completedGpuTicket.store(published);
            RetireReady(done);
        }
        while (!device.IsDeviceLost() && _spanCount && _spans[0].Ticket <= done) {
            auto& span = _spans[0];
            radray::vector<PublishedTimestamp> timestamps;
            radray::vector<HostBufferWrite> writes;
            if (!pipe.Collect(span.Ticket, writes, timestamps) || device.IsDeviceLost()) {
                terminal = true;
                break;
            }
            for (auto& value : timestamps) {
                std::lock_guard lock(value.Pool->Mutex);
                auto& slot = value.Pool->Slots[value.Slot];
                if (slot.Sequence == span.FirstPacket) slot = {span.FirstPacket, value.Ticks, true};
            }
            if (!writes.empty()) {
                std::lock_guard lock(_publishMutex);
                _writes.push_back({span.FirstPacket, std::move(writes)});
                _hasWrites.store(true);
            }
            span.Readback = false;
            --_pendingReads;
            RetireReady(done);
        }
    }
    const bool lost = device.IsDeviceLost();
    OnSlotAvailableTelemetry();
    if (terminal || lost) _flags.store(LUCIORA_GPU_SUBMIT_FLAG_TERMINAL_ERROR | (lost ? uint32_t(LUCIORA_GPU_SUBMIT_FLAG_DEVICE_LOST) : 0u));
    _session.NotifyProgress();
    return Open();
}

void SubmissionTracker::OnSlotAvailableTelemetry() {
    luciora_gpu_batch_telemetry report;
    if (!_renderer.Pipeline().PopTelemetry(report)) return;
    std::lock_guard lock(_telemetryMutex);
    do {
        _telemetry.push_back(report);
    } while (_renderer.Pipeline().PopTelemetry(report));
}

bool SubmissionTracker::OnSlotAvailable() {
    return Collect();
}

void SubmissionTracker::DeviceFailure() {
    Collect(true);
}

bool SubmissionTracker::Query(luciora_gpu_query_pool* pool, uint32_t first, std::span<luciora_gpu_query_sample> samples, luciora_gpu_wait_result& out) {
    SampleProgress();
    Snapshot(out);
    if (!ResolveHandle(_owner, pool)) return false;
    auto& storage = *pool->Storage;
    std::lock_guard lock(storage.Mutex);
    if (first > storage.Slots.size() || samples.size() > storage.Slots.size() - first) return false;
    for (size_t i = 0; i < samples.size(); ++i) {
        const auto& slot = storage.Slots[first + i];
        samples[i] = {slot.Available && slot.Sequence <= out.completed_sequence ? slot.Sequence : 0, slot.Ticks};
    }
    return true;
}

uint32_t SubmissionTracker::Drain(std::span<luciora_gpu_batch_telemetry> out) {
    std::lock_guard lock(_telemetryMutex);
    const auto count = std::min(out.size(), _telemetry.size());
    for (size_t i = 0; i < count; ++i) {
        out[i] = _telemetry.front();
        _telemetry.pop_front();
    }
    return static_cast<uint32_t>(count);
}
}  // namespace luciora
