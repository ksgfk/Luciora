#include <luciora/graph/frame_plan.h>

namespace luciora {
CountingUpstream::CountingUpstream(std::pmr::memory_resource& upstream) noexcept
    : _upstream(upstream) {}

void* CountingUpstream::do_allocate(size_t bytes, size_t alignment) {
    void* data = _upstream.allocate(bytes, alignment);
    ++Calls;
    Bytes += bytes;
    return data;
}

void CountingUpstream::do_deallocate(void* data, size_t bytes, size_t alignment) {
    _upstream.deallocate(data, bytes, alignment);
}

bool CountingUpstream::do_is_equal(const std::pmr::memory_resource& other) const noexcept {
    return this == &other;
}

}  // namespace luciora
