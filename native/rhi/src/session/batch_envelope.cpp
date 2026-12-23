#include <luciora/session/batch_envelope.h>

#include <bit>

#include <climits>
#include <cstring>

namespace luciora {
namespace {
template <class T>
bool ValidArray(const T* data, uint64_t count, uint64_t limit) {
    return count <= limit && count <= PTRDIFF_MAX / sizeof(T) && (!count || data);
}

template <class T>
T* Copy(std::pmr::memory_resource& arena, const T* data, size_t count, size_t alignment = alignof(T)) {
    if (!count) return nullptr;
    auto* copy = static_cast<T*>(arena.allocate(count * sizeof(T), alignment));
    std::memcpy(copy, data, count * sizeof(T));
    return copy;
}

}  // namespace

std::pmr::memory_resource& BatchEnvelope::Memory() noexcept {
    return _arena;
}

bool ValidSurfaceState(const luciora_gpu_surface_state& state) noexcept {
    constexpr uint32_t kAllowedFlags = LUCIORA_GPU_SURFACE_STATE_VISIBLE | LUCIORA_GPU_SURFACE_STATE_VSYNC | LUCIORA_GPU_SURFACE_STATE_ALLOW_TEARING | LUCIORA_GPU_SURFACE_STATE_RECREATE | LUCIORA_GPU_SURFACE_STATE_HIDDEN | LUCIORA_GPU_SURFACE_STATE_DISPLAY_CHANGED | LUCIORA_GPU_SURFACE_STATE_LOW_LATENCY | LUCIORA_GPU_SURFACE_STATE_DISABLE_PACING | LUCIORA_GPU_SURFACE_STATE_REFLEX | LUCIORA_GPU_SURFACE_STATE_REFLEX_BOOST;
    constexpr uint32_t kLatency = LUCIORA_GPU_SURFACE_STATE_LOW_LATENCY | LUCIORA_GPU_SURFACE_STATE_DISABLE_PACING | LUCIORA_GPU_SURFACE_STATE_REFLEX | LUCIORA_GPU_SURFACE_STATE_REFLEX_BOOST;
    return (state.back_buffer_count == 0 || state.back_buffer_count == 2 || state.back_buffer_count == 3) &&
           std::popcount(state.flags & kLatency) <= 1 && !(state.flags & ~kAllowedFlags) && !((state.flags & LUCIORA_GPU_SURFACE_STATE_VISIBLE) && (state.flags & LUCIORA_GPU_SURFACE_STATE_HIDDEN));
}

bool BatchEnvelope::Freeze(const luciora_gpu_batch_desc& input) {
    auto desc = input;
    if (!ValidSurfaceState(desc.surface) ||
        desc.struct_size != sizeof(desc) || desc.reserved || desc.query_reserved ||
        desc.reserved_before_queries[0] || desc.reserved_before_queries[1] ||
        desc.reserved_after_queries[0] || desc.reserved_after_queries[1] ||
        (desc.flags & ~(LUCIORA_GPU_BATCH_MEASURE | LUCIORA_GPU_BATCH_BORROW_POOLED)) ||
        desc.dirty_ranges || desc.dirty_count || !ValidArray(desc.queries, desc.query_count, UINT32_MAX)) {
        return false;
    }
    const bool borrow = (desc.flags & LUCIORA_GPU_BATCH_BORROW_POOLED) != 0;
    auto freeze = [&](const void*& data, uint64_t size) {
        const auto* bytes = static_cast<const radray::byte*>(data);
        if (!ValidArray(bytes, size, PTRDIFF_MAX)) return false;
        if (!borrow) data = Copy(_arena, bytes, size, 8);
        return true;
    };
    if (!freeze(desc.commands, desc.command_bytes) || !freeze(desc.uploads, desc.upload_bytes) ||
        !freeze(desc.instance_uploads, desc.instance_upload_bytes)) {
        return false;
    }
    desc.flags &= ~LUCIORA_GPU_BATCH_BORROW_POOLED;
    if (!borrow) desc.queries = Copy(_arena, desc.queries, desc.query_count);
    Batch = desc;
    return true;
}

void BatchEnvelope::Reset() {
    Resources.Clear();
    Shadows.clear();
    Batch = {};
    _arena.release();
}
}  // namespace luciora
