#pragma once

#include <cstdint>
#include <span>

#include <radray/runtime/rdg.h>
#include <radray/types.h>
#include <raynium/abi/resource_handles.h>

namespace raynium {
struct TimestampTarget {
    radray::IntrusivePtr<QueryPoolStorage> Pool;
    uint32_t Slot{};
};

struct PublishedTimestamp {
    radray::IntrusivePtr<QueryPoolStorage> Pool;
    uint32_t Slot{};
    uint64_t Sequence{};
    uint64_t Ticks{};
};

class FrameTimestamps final {
public:
    bool Prepare(radray::gpu::Device& device, radray::gpu::CommandQueue& queue, std::span<const TimestampTarget> writes, bool sampleWorld = false);
    void Reset(radray::RDGBuilder& graph) const;
    void Write(radray::RDGBuilder& graph, uint32_t physicalIndex) const;
    void Resolve(radray::RDGBuilder& graph) const;
    void WriteInline(radray::gpu::CommandBuffer& commands, uint32_t index) const;
    bool SamplingWorld() const noexcept;
    uint32_t BeginWorldZone(radray::gpu::CommandBuffer& commands, const char* name) const;
    void EndWorldZone(radray::gpu::CommandBuffer& commands, uint32_t zone) const;
    void Submitted(uint64_t sequence);
    uint64_t Sequence() const noexcept;
    bool Collect(uint64_t completed, radray::vector<PublishedTimestamp>& output);

private:
    struct Storage {
        radray::unique_ptr<radray::gpu::QueryPool> Queries;
        radray::unique_ptr<radray::gpu::Buffer> Readback;
        const uint64_t* Mapped{};
    };

    radray::unique_ptr<Storage> _storage;
    radray::gpu::BufferStates _state{radray::gpu::BufferState::Undefined};
    radray::vector<TimestampTarget> _writes;
    uint64_t _sequence{};
    uint64_t _mask{};
    bool _sampleWorld{};
    double _tickNs{};
    mutable uint32_t _zoneCount{};
    mutable radray::array<const char*, 64> _zones{};
};
}  // namespace raynium
