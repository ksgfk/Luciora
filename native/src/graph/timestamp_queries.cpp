#include <raynium/graph/timestamp_queries.h>

#include <limits>
#include <utility>

#include <radray/logger.h>
#include <radray/profiler.h>

namespace raynium {
bool FrameTimestamps::Prepare(
    radray::gpu::Device& device,
    radray::gpu::CommandQueue& queue,
    std::span<const TimestampTarget> writes, bool sampleWorld) {
    if (_sequence) RADRAY_ABORT("Cannot reuse in-flight timestamp storage");
    _writes.assign(writes.begin(), writes.end());
    const auto bits = queue.GetTimestampValidBits();
    _sampleWorld = sampleWorld && bits > 0 && bits <= 64 && device.GetCapabilities().Features.TimestampQueries;
    _zoneCount = 0;
    if (writes.empty() && !_sampleWorld) return true;
    if (!bits || bits > 64 || !device.GetCapabilities().Features.TimestampQueries || writes.size() > UINT32_MAX - 2 * _zones.size()) return false;
    _mask = std::numeric_limits<uint64_t>::max() >> (64 - bits);
    const auto count = uint32_t(writes.size() + (_sampleWorld ? 2 * _zones.size() : 0));
    if (!_storage || _storage->Queries->GetCount() < count) {
        const uint64_t size = uint64_t(count) * sizeof(uint64_t);
        auto pool = device.CreateQueryPool({radray::gpu::QueryType::Timestamp, count, "Raynium frame timestamps"}).Release();
        if (!pool) return false;
        auto buffer = device.CreateBuffer({
                                              .Size = size,
                                              .Memory = radray::gpu::MemoryType::HostReadBack,
                                              .Usage = radray::gpu::BufferUse::CopyDestination | radray::gpu::BufferUse::MapRead,
                                          })
                          .Release();
        if (!buffer) return false;
        auto* mapped = static_cast<const uint64_t*>(buffer->GetMappedData().Get());
        if (!mapped) return false;
        _storage = radray::make_unique<Storage>(std::move(pool), std::move(buffer), mapped);
        _state = radray::gpu::BufferState::Undefined;
    }
    if (_sampleWorld) _tickNs = _storage->Queries->GetTimestampCalibration(&queue).TickPeriodNs;
    return true;
}

bool FrameTimestamps::SamplingWorld() const noexcept { return _sampleWorld; }

uint32_t FrameTimestamps::BeginWorldZone(radray::gpu::CommandBuffer& commands, const char* name) const {
    if (_zoneCount >= _zones.size()) return UINT32_MAX;
    const uint32_t zone = _zoneCount++;
    _zones[zone] = name;
    WriteInline(commands, uint32_t(_writes.size()) + 2 * zone);
    return zone;
}

void FrameTimestamps::EndWorldZone(radray::gpu::CommandBuffer& commands, uint32_t zone) const {
    if (zone != UINT32_MAX) WriteInline(commands, uint32_t(_writes.size()) + 2 * zone + 1);
}

void FrameTimestamps::Reset(radray::RDGBuilder& graph) const {
    if (_writes.empty() && !_sampleWorld) return;
    struct ResetOp {
        radray::gpu::QueryPool* Pool;
        uint32_t Count;
    };
    auto pass = graph.AddCopyPass(
                         "Reset user timestamps",
                         ResetOp{_storage->Queries.get(), uint32_t(_writes.size() + (_sampleWorld ? 2 * _zones.size() : 0))},
                         +[](const ResetOp& reset, radray::RDGCopyPassContext& ctx) noexcept {
                             ctx.GetCommandBuffer().ResetQueryPool(reset.Pool, 0, reset.Count);
                             return true;
                         })
                    .NeverCull()
                    .GetHandle();
    graph.AddOrderBarrier(pass);
}

void FrameTimestamps::Write(radray::RDGBuilder& graph, uint32_t physicalIndex) const {
    auto pass = graph.AddCopyPass(
                         "Write user timestamp",
                         radray::gpu::QueryTimestampDescriptor{_storage->Queries.get(), radray::gpu::QueryPipelineStage::Bottom, physicalIndex},
                         +[](const radray::gpu::QueryTimestampDescriptor& write, radray::RDGCopyPassContext& ctx) noexcept {
                             ctx.GetCommandBuffer().WriteTimestamp(write);
                             return true;
                         })
                    .NeverCull()
                    .GetHandle();
    graph.AddOrderBarrier(pass);
}

void FrameTimestamps::WriteInline(radray::gpu::CommandBuffer& commands, uint32_t index) const {
    commands.WriteTimestamp({_storage->Queries.get(), radray::gpu::QueryPipelineStage::Bottom, index});
}

void FrameTimestamps::Resolve(radray::RDGBuilder& graph) const {
    if (_writes.empty() && !_sampleWorld) return;
    struct ResolveOp {
        const FrameTimestamps* Owner;
        radray::RDGBufferHandle Buffer;
    };
    auto buffer = graph.ImportBuffer(_storage->Readback.get(), _state, radray::gpu::BufferState::HostRead);
    auto pass = graph.AddCopyPass(
                         "Resolve user timestamps",
                         ResolveOp{this, buffer},
                         +[](const ResolveOp& data, radray::RDGCopyPassContext& ctx) noexcept {
                             auto slice = ctx.ResolveBuffer(data.Buffer);
                             const auto& owner = *data.Owner;
                             const auto count = uint32_t(owner._writes.size()) + 2 * owner._zoneCount;
                             if (count) ctx.GetCommandBuffer().ResolveQueryData({owner._storage->Queries.get(), 0, count, slice.Buffer.Get(), slice.Offset});
                             return true;
                         })
                    .WriteBuffer(buffer)
                    .NeverCull()
                    .GetHandle();
    graph.AddOrderBarrier(pass);
}

void FrameTimestamps::Submitted(uint64_t sequence) {
    if (_writes.empty() && !_sampleWorld) return;
    _sequence = sequence;
    _state = radray::gpu::BufferState::HostRead;
}

uint64_t FrameTimestamps::Sequence() const noexcept {
    return _sequence;
}

bool FrameTimestamps::Collect(uint64_t completed, radray::vector<PublishedTimestamp>& output) {
    if (!_sequence || _sequence > completed) return true;
    const size_t bytes = (_writes.size() + 2 * _zoneCount) * sizeof(uint64_t);
    if (bytes && !_storage->Readback->InvalidateMappedRange({0, bytes})) return false;
    // The last write to a logical slot wins, including when multiple writes share one submission.
    for (size_t i = 0; i < _writes.size(); ++i) {
        const auto& write = _writes[i];
        output.push_back({write.Pool, write.Slot, _sequence, _storage->Mapped[i] & _mask});
    }
#ifdef RADRAY_ENABLE_PROFILER
    for (uint32_t i = 0; i < _zoneCount; ++i) {
        const auto* times = _storage->Mapped + _writes.size() + 2 * i;
        RADRAY_PROFILE_PLOT(_zones[i], double((times[1] - times[0]) & _mask) * _tickNs);
    }
#endif
    _zoneCount = 0;
    _sampleWorld = false;
    _writes.clear();
    _sequence = 0;
    return true;
}
}  // namespace raynium
