#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <span>

#include <raynium/session/batch_envelope.h>
#include <raynium/session/render_channel.h>
#include <raynium/session/renderer.h>

namespace raynium {
// The producer and worker counters occupy separate cache lines.
class SubmissionTracker final {
public:
    SubmissionTracker(rn_renderer* owner, RenderChannel& session, Renderer& renderer);
    ~SubmissionTracker();
    uint64_t Completed() const noexcept;
    uint64_t Enqueued() const noexcept;
    bool WaitPacing(const rn_surface_state& state, uint64_t timeoutNs, rn_pacing_result& result);
    void MarkLatency(uint64_t frameId, radray::gpu::LatencyMarker marker);
    bool Wait(uint64_t sequence, int64_t timeoutNs, rn_wait_result& out);
    bool Flush(rn_wait_result& out);
    void Snapshot(rn_wait_result& out);
    bool Open();
    bool Query(rn_query_pool* pool, uint32_t first, std::span<rn_query_sample> samples, rn_wait_result& out);
    uint32_t Drain(std::span<rn_batch_telemetry> out);
    void DeviceFailure();
    void SettleDeviceLoss();

    void Consume(BatchEnvelope& envelope);

    void SampleProgress();

private:
    friend class RendererFrontend;
    struct PublishedWrites {
        uint64_t Sequence{};
        radray::vector<HostBufferWrite> Writes;
    };

    bool Collect(bool terminal = false);
    bool OnSlotAvailable();
    void OnSlotAvailableTelemetry();
    void Advance(uint64_t done);
    bool FailInput(rn_submit_result& out);

    rn_renderer* _owner{};
    RenderChannel& _session;
    Renderer& _renderer;
    uint64_t _nextLatencyFrame{};
    alignas(64) std::atomic<uint64_t> _consumed{};
    std::atomic<uint64_t> _submitted{};
    std::atomic<uint64_t> _presented{};
    alignas(64) std::atomic<uint64_t> _completed{};
    struct TicketSpan {
        uint64_t Ticket{}, FirstPacket{}, LastPacket{};
        bool Readback{};
    };
    void RetireReady(uint64_t done);
    std::mutex _progressMutex;
    radray::array<TicketSpan, 2> _spans{};
    size_t _spanCount{};
    size_t _pendingReads{};
    uint64_t _submittedGpuTicket{};
    std::atomic<uint64_t> _completedGpuTicket{};
    std::atomic<uint32_t> _flags{};
    uint64_t _enqueued{};
    std::mutex _publishMutex;
    std::mutex _telemetryMutex;
    std::atomic<bool> _hasWrites{};
    radray::deque<PublishedWrites> _writes;
    radray::deque<rn_batch_telemetry> _telemetry;
};
}  // namespace raynium
