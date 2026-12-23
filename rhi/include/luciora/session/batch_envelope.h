#pragma once

#include <cstddef>
#include <cstdint>
#include <memory_resource>

#include <radray/memory.h>
#include <radray/types.h>
#include <luciora/session/pending_resource_ops.h>

namespace luciora {
bool ValidSurfaceState(const luciora_gpu_surface_state& state) noexcept;

class BatchEnvelope final {
public:
    bool Freeze(const luciora_gpu_batch_desc& input);
    void Reset();
    std::pmr::memory_resource& Memory() noexcept;

    luciora_gpu_batch_desc Batch{};
    uint64_t Sequence{}, NativeSubmitNs{};
    PendingResourceOps Resources;
    radray::vector<ShadowWrite> Shadows;

private:
    static constexpr size_t kInitialArenaBytes = 64 * 1024;

    radray::HeapMemoryResource _heap;
    alignas(std::max_align_t) radray::array<radray::byte, kInitialArenaBytes> _initial;
    std::pmr::monotonic_buffer_resource _arena{_initial.data(), _initial.size(), &_heap};
};
}  // namespace luciora
