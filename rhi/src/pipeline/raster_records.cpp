#include <luciora/pipeline/raster_records.h>

namespace luciora::wire {
bool ValidWireHeader(const Pass& header, size_t length) noexcept {
    return header.Depth <= 1 && length == sizeof(Pass) + (uint64_t(header.Colors) + header.Depth) * sizeof(Attachment) &&
           header.Area.X >= 0 && header.Area.Y >= 0 && header.Area.Width && header.Area.Height;
}

bool ValidWireHeader(const Draw& header, size_t length) noexcept {
    return header.Kind <= 4 && header.Bindings <= 256 && !(header.Push % 4) &&
           length == sizeof(Draw) + uint64_t(header.Bindings) * sizeof(Binding) + ((uint64_t(header.Push) + 7) & ~uint64_t(7));
}

}  // namespace luciora::wire
