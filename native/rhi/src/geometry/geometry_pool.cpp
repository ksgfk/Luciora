#include <luciora/geometry/geometry_pool.h>

#include <algorithm>
#include <limits>
#include <utility>

#include <fmt/format.h>
#include <radray/allocator.h>
#include <radray/logger.h>
#include <radray/profiler.h>

namespace luciora {
namespace detail {
struct GeometryPoolPage {
    GeometryPoolPage(
        uint32_t pageIndex,
        uint32_t stride,
        uint32_t capacity,
        radray::IntrusivePtr<radray::GpuBuffer> buffer)
        : PageIndex(pageIndex),
          Stride(stride),
          Capacity(capacity),
          Buffer(std::move(buffer)),
          Allocator(capacity) {}

    uint32_t PageIndex{};
    uint32_t Stride{};
    uint32_t Capacity{};
    uint32_t UsedElements{};
    radray::IntrusivePtr<radray::GpuBuffer> Buffer;
    radray::BestFitAllocator Allocator;
};
}  // namespace detail

namespace {
bool ValidateGeometryPoolDesc(
    radray::gpu::Device& device,
    const GeometryPoolDesc& desc,
    uint32_t& outMaxPageCapacity,
    uint32_t& outMaxDeviceElements) {
    if (!desc.Stride || !desc.InitialPageCapacity) {
        RADRAY_ERR_LOG("Invalid GeometryPoolDesc: stride={} initial={}", desc.Stride, desc.InitialPageCapacity);
        return false;
    }
    const uint64_t deviceLimit = device.GetCapabilities().Limits.MaxBufferSize;
    const uint64_t maxBytes = deviceLimit
                                  ? std::min<uint64_t>(deviceLimit, std::numeric_limits<uint32_t>::max())
                                  : uint64_t{std::numeric_limits<uint32_t>::max()};
    const uint64_t maxElements = maxBytes / desc.Stride;
    if (!maxElements || desc.InitialPageCapacity > maxElements) {
        RADRAY_ERR_LOG(
            "GeometryPool initial capacity {} (stride {}) exceeds max device elements {}",
            desc.InitialPageCapacity, desc.Stride, maxElements);
        return false;
    }
    outMaxDeviceElements = static_cast<uint32_t>(std::min<uint64_t>(maxElements, std::numeric_limits<uint32_t>::max()));
    const uint32_t requestedMax = desc.MaxPageCapacity ? std::max(desc.MaxPageCapacity, desc.InitialPageCapacity) : desc.InitialPageCapacity;
    outMaxPageCapacity = std::min(requestedMax, outMaxDeviceElements);
    return true;
}

radray::IntrusivePtr<radray::GpuBuffer> CreatePoolBuffer(
    radray::gpu::Device& device,
    uint64_t bytes,
    radray::gpu::BufferUses usage,
    const radray::string& debugNamePrefix,
    uint32_t pageIndex) {
    auto created = radray::GpuBuffer::Create(device, {.Size = bytes, .Usage = usage});
    if (!created) return {};
    auto buffer = created.Release();
    if (!debugNamePrefix.empty()) {
        buffer->GetBuffer()->SetDebugName(fmt::format("{}[{}]", debugNamePrefix, pageIndex));
    }
    return buffer;
}

void TrimPages(radray::vector<radray::shared_ptr<detail::GeometryPoolPage>>& pages) noexcept {
    for (auto& page : pages) {
        if (page && page->UsedElements == 0) page.reset();
    }
    while (!pages.empty() && !pages.back()) pages.pop_back();
}

uint64_t SumCapacityBytes(const radray::vector<radray::shared_ptr<detail::GeometryPoolPage>>& pages, uint32_t stride) noexcept {
    uint64_t bytes = 0;
    for (const auto& page : pages) {
        if (page) bytes += uint64_t{page->Capacity} * stride;
    }
    return bytes;
}

uint64_t SumAllocatedBytes(const radray::vector<radray::shared_ptr<detail::GeometryPoolPage>>& pages, uint32_t stride) noexcept {
    uint64_t bytes = 0;
    for (const auto& page : pages) {
        if (page) bytes += uint64_t{page->UsedElements} * stride;
    }
    return bytes;
}
}  // namespace

GeometryAllocation::GeometryAllocation(
    radray::shared_ptr<detail::GeometryPoolPage> page,
    uint32_t offset,
    uint32_t count) noexcept
    : _page(std::move(page)), _offset(offset), _count(count) {}

GeometryAllocation::~GeometryAllocation() noexcept {
    Reset();
}

GeometryAllocation::GeometryAllocation(GeometryAllocation&& other) noexcept
    : _page(std::move(other._page)),
      _offset(std::exchange(other._offset, 0u)),
      _count(std::exchange(other._count, 0u)) {}

GeometryAllocation& GeometryAllocation::operator=(GeometryAllocation&& other) noexcept {
    if (this != &other) {
        Reset();
        _page = std::move(other._page);
        _offset = std::exchange(other._offset, 0u);
        _count = std::exchange(other._count, 0u);
    }
    return *this;
}

GeometryAllocation::operator bool() const noexcept {
    return IsValid();
}

bool GeometryAllocation::IsValid() const noexcept {
    return _page != nullptr && _count != 0u;
}

radray::IntrusivePtr<radray::GpuBuffer> GeometryAllocation::GetGpuBuffer() const noexcept {
    return _page ? _page->Buffer : radray::IntrusivePtr<radray::GpuBuffer>{};
}

uint32_t GeometryAllocation::GetPageIndex() const noexcept {
    return _page ? _page->PageIndex : 0u;
}

uint64_t GeometryAllocation::GetByteOffset() const noexcept {
    return _page ? uint64_t{_offset} * _page->Stride : 0u;
}

uint64_t GeometryAllocation::GetByteSize() const noexcept {
    return _page ? uint64_t{_count} * _page->Stride : 0u;
}

void GeometryAllocation::Reset() noexcept {
    if (_page && _count) {
        _page->Allocator.Destroy({_offset, _count});
        _page->UsedElements -= _count;
    }
    _page.reset();
    _offset = 0u;
    _count = 0u;
}

bool PagedGeometryPool::Create(
    radray::gpu::Device& device,
    const GeometryPoolDesc& desc,
    radray::unique_ptr<PagedGeometryPool>& out) {
    if (out) RADRAY_ABORT("PagedGeometryPool output occupied");
    uint32_t maxPageCapacity = 0;
    uint32_t maxDeviceElements = 0;
    if (!ValidateGeometryPoolDesc(device, desc, maxPageCapacity, maxDeviceElements)) return false;
    out = radray::unique_ptr<PagedGeometryPool>(new PagedGeometryPool(
        device,
        desc.Stride,
        desc.InitialPageCapacity,
        maxPageCapacity,
        maxDeviceElements,
        desc.Usage | radray::gpu::BufferUse::CopyDestination,
        desc.DebugNamePrefix));
    return true;
}

PagedGeometryPool::PagedGeometryPool(
    radray::gpu::Device& device,
    uint32_t stride,
    uint32_t initialPageCapacity,
    uint32_t maxPageCapacity,
    uint32_t maxDeviceElements,
    radray::gpu::BufferUses usage,
    radray::string debugNamePrefix) noexcept
    : _device(device),
      _stride(stride),
      _initialPageCapacity(initialPageCapacity),
      _maxPageCapacity(maxPageCapacity),
      _maxDeviceElements(maxDeviceElements),
      _usage(usage),
      _debugNamePrefix(std::move(debugNamePrefix)) {}

PagedGeometryPool::~PagedGeometryPool() noexcept = default;

uint32_t PagedGeometryPool::ComputeSlotCapacity(uint32_t slot, uint32_t minElements) const noexcept {
    uint64_t cap = _initialPageCapacity;
    for (uint32_t i = 0; i < slot && cap < _maxPageCapacity; ++i) {
        cap = std::min<uint64_t>(cap * 2u, _maxPageCapacity);
    }
    return static_cast<uint32_t>(std::min<uint64_t>(std::max<uint64_t>(cap, minElements), _maxDeviceElements));
}

radray::shared_ptr<detail::GeometryPoolPage> PagedGeometryPool::CreatePage(uint32_t slot, uint32_t capacity) {
    auto buffer = CreatePoolBuffer(_device, uint64_t{capacity} * _stride, _usage, _debugNamePrefix, slot);
    if (!buffer) return {};
    return radray::make_shared<detail::GeometryPoolPage>(slot, _stride, capacity, std::move(buffer));
}

std::optional<GeometryAllocation> PagedGeometryPool::TryAllocateInPage(uint32_t pageIndex, uint32_t count) {
    if (!count || pageIndex >= _pages.size()) return std::nullopt;
    auto& page = _pages[pageIndex];
    if (!page) return std::nullopt;
    const auto alloc = page->Allocator.Allocate(count);
    if (!alloc) return std::nullopt;
    page->UsedElements += alloc->Count;
#ifdef RADRAY_ENABLE_PROFILER
    static uint64_t existingPageAllocations = 0;
    if ((++existingPageAllocations & 63u) == 0u)
        RADRAY_PROFILE_PLOT("Luciora.Geometry.Paged.ExistingPageAllocations", double(existingPageAllocations));
#endif
    return GeometryAllocation{page, alloc->Offset, alloc->Count};
}

std::optional<GeometryAllocation> PagedGeometryPool::Allocate(uint32_t count) {
    if (!count || count > _maxDeviceElements) return std::nullopt;
    for (uint32_t i = 0; i < _pages.size(); ++i) {
        if (auto allocation = TryAllocateInPage(i, count)) return allocation;
    }
    uint32_t slot = static_cast<uint32_t>(_pages.size());
    for (uint32_t i = 0; i < _pages.size(); ++i) {
        if (!_pages[i]) {
            slot = i;
            break;
        }
    }
#ifdef RADRAY_ENABLE_PROFILER
    static uint64_t pageMisses = 0;
    RADRAY_PROFILE_PLOT("Luciora.Geometry.Paged.PageMisses", double(++pageMisses));
#endif
    auto page = CreatePage(slot, ComputeSlotCapacity(slot, count));
    if (!page) {
#ifdef RADRAY_ENABLE_PROFILER
        static uint64_t allocationFailures = 0;
        RADRAY_PROFILE_PLOT("Luciora.Geometry.Paged.AllocationFailures", double(++allocationFailures));
#endif
        return std::nullopt;
    }
#ifdef RADRAY_ENABLE_PROFILER
    static uint64_t pagesCreated = 0;
    static uint64_t pageBytes = 0;
    RADRAY_PROFILE_PLOT("Luciora.Geometry.Paged.PagesCreated", double(++pagesCreated));
    pageBytes += uint64_t{page->Capacity} * _stride;
    RADRAY_PROFILE_PLOT("Luciora.Geometry.Paged.PageBytesCreated", double(pageBytes));
#endif
    const auto alloc = page->Allocator.Allocate(count);
    if (!alloc) return std::nullopt;
    page->UsedElements += alloc->Count;
    if (slot == _pages.size()) {
        _pages.push_back(page);
    } else {
        _pages[slot] = page;
    }
    return GeometryAllocation{std::move(page), alloc->Offset, alloc->Count};
}

void PagedGeometryPool::TrimEmptyPages() noexcept {
    TrimPages(_pages);
}

uint64_t PagedGeometryPool::GetCapacityBytes() const noexcept { return SumCapacityBytes(_pages, _stride); }

uint64_t PagedGeometryPool::GetAllocatedBytes() const noexcept { return SumAllocatedBytes(_pages, _stride); }
}  // namespace luciora
