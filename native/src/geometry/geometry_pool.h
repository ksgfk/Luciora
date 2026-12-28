#pragma once

#include <cstdint>
#include <optional>
#include <type_traits>

#include <radray/gpu/types.h>
#include <radray/intrusive_ptr.h>
#include <radray/runtime/gpu_resource.h>
#include <radray/types.h>

namespace luciora {
namespace detail {
struct GeometryPoolPage;
}

struct GeometryPoolDesc {
    uint32_t Stride{};
    uint32_t InitialPageCapacity{};
    uint32_t MaxPageCapacity{};
    radray::gpu::BufferUses Usage{radray::gpu::BufferUse::UNKNOWN};
    radray::string DebugNamePrefix;
};

class GeometryAllocation final {
public:
    GeometryAllocation() noexcept = default;
    ~GeometryAllocation() noexcept;
    GeometryAllocation(const GeometryAllocation&) = delete;
    GeometryAllocation& operator=(const GeometryAllocation&) = delete;
    GeometryAllocation(GeometryAllocation&& other) noexcept;
    GeometryAllocation& operator=(GeometryAllocation&& other) noexcept;

    explicit operator bool() const noexcept;
    bool IsValid() const noexcept;
    radray::IntrusivePtr<radray::GpuBuffer> GetGpuBuffer() const noexcept;
    uint32_t GetPageIndex() const noexcept;
    uint64_t GetByteOffset() const noexcept;
    uint64_t GetByteSize() const noexcept;
    void Reset() noexcept;

private:
    friend class PagedGeometryPool;

    GeometryAllocation(radray::shared_ptr<detail::GeometryPoolPage> page, uint32_t offset, uint32_t count) noexcept;

    radray::shared_ptr<detail::GeometryPoolPage> _page;
    uint32_t _offset{};
    uint32_t _count{};
};
static_assert(std::is_nothrow_destructible_v<GeometryAllocation>);
static_assert(std::is_nothrow_move_constructible_v<GeometryAllocation>);
static_assert(std::is_nothrow_move_assignable_v<GeometryAllocation>);

// Sparse pages with stepped growth. Live allocations keep their original page and byte offset.
class PagedGeometryPool final {
public:
    static bool Create(
        radray::gpu::Device& device,
        uint64_t maxBufferSize,
        const GeometryPoolDesc& desc,
        radray::unique_ptr<PagedGeometryPool>& out);
    ~PagedGeometryPool() noexcept;
    PagedGeometryPool(const PagedGeometryPool&) = delete;
    PagedGeometryPool& operator=(const PagedGeometryPool&) = delete;

    std::optional<GeometryAllocation> Allocate(uint32_t count);
    void TrimEmptyPages() noexcept;

    uint64_t GetCapacityBytes() const noexcept;
    uint64_t GetAllocatedBytes() const noexcept;

private:
    PagedGeometryPool(
        radray::gpu::Device& device,
        uint32_t stride,
        uint32_t initialPageCapacity,
        uint32_t maxPageCapacity,
        uint32_t maxDeviceElements,
        radray::gpu::BufferUses usage,
        radray::string debugNamePrefix) noexcept;

    std::optional<GeometryAllocation> TryAllocateInPage(uint32_t pageIndex, uint32_t count);
    uint32_t ComputeSlotCapacity(uint32_t slot, uint32_t minElements) const noexcept;
    radray::shared_ptr<detail::GeometryPoolPage> CreatePage(uint32_t slot, uint32_t capacity);

    radray::gpu::Device& _device;
    uint32_t _stride{};
    uint32_t _initialPageCapacity{};
    uint32_t _maxPageCapacity{};
    uint32_t _maxDeviceElements{};
    radray::gpu::BufferUses _usage{radray::gpu::BufferUse::UNKNOWN};
    radray::string _debugNamePrefix;
    radray::vector<radray::shared_ptr<detail::GeometryPoolPage>> _pages;
};
}  // namespace luciora
