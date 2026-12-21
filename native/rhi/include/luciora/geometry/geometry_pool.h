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

struct GeometryRelocation {
    radray::IntrusivePtr<radray::GpuBuffer> Source;
    radray::IntrusivePtr<radray::GpuBuffer> Destination;
    uint64_t CopyBytes{};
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
    radray::gpu::Buffer* GetBuffer() const noexcept;
    uint32_t GetPageIndex() const noexcept;
    uint32_t GetFirstElement() const noexcept;
    uint32_t GetElementCount() const noexcept;
    uint32_t GetStride() const noexcept;
    uint64_t GetByteOffset() const noexcept;
    uint64_t GetByteSize() const noexcept;
    radray::gpu::VertexBufferView GetVertexBufferView() const noexcept;
    radray::gpu::IndexBufferView GetIndexBufferView() const noexcept;
    void Reset() noexcept;

private:
    friend class PagedGeometryPool;
    friend class ElasticGeometryPool;

    GeometryAllocation(radray::shared_ptr<detail::GeometryPoolPage> page, uint32_t offset, uint32_t count) noexcept;

    radray::shared_ptr<detail::GeometryPoolPage> _page;
    uint32_t _offset{};
    uint32_t _count{};
};
static_assert(std::is_nothrow_destructible_v<GeometryAllocation>);
static_assert(std::is_nothrow_move_constructible_v<GeometryAllocation>);
static_assert(std::is_nothrow_move_assignable_v<GeometryAllocation>);

// Sparse multi-page strided GPU buffer pool with stepped page growth and most-filled selection.
class PagedGeometryPool final {
public:
    static bool Create(radray::gpu::Device& device, const GeometryPoolDesc& desc, radray::unique_ptr<PagedGeometryPool>& out);
    ~PagedGeometryPool() noexcept;
    PagedGeometryPool(const PagedGeometryPool&) = delete;
    PagedGeometryPool& operator=(const PagedGeometryPool&) = delete;

    std::optional<GeometryAllocation> Allocate(uint32_t count);
    std::optional<GeometryAllocation> AllocateMostFilled(uint32_t count);
    std::optional<GeometryAllocation> TryAllocateInPage(uint32_t pageIndex, uint32_t count);
    std::optional<uint32_t> FindMostFilledPage(uint32_t count, uint32_t excludePage = UINT32_MAX) const noexcept;
    void TrimEmptyPages() noexcept;

    uint32_t GetStride() const noexcept;
    uint32_t GetPageSlots() const noexcept;
    uint32_t GetPageCount() const noexcept;
    uint32_t GetPageUsedElements(uint32_t pageIndex) const noexcept;
    uint32_t GetPageCapacityElements(uint32_t pageIndex) const noexcept;
    uint64_t GetCapacityBytes() const noexcept;
    uint64_t GetAllocatedBytes() const noexcept;
    uint64_t GetFreeBytes() const noexcept;

private:
    PagedGeometryPool(
        radray::gpu::Device& device,
        uint32_t stride,
        uint32_t initialPageCapacity,
        uint32_t maxPageCapacity,
        uint32_t maxDeviceElements,
        radray::gpu::BufferUses usage,
        radray::string debugNamePrefix) noexcept;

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

// Single-page-first strided GPU buffer pool that grows 2x and shrinks at <= 1/4 high-water mark in place,
// overflowing to sparse secondary pages only when exceeding MaxPageCapacity.
class ElasticGeometryPool final {
public:
    static bool Create(radray::gpu::Device& device, const GeometryPoolDesc& desc, radray::unique_ptr<ElasticGeometryPool>& out);
    ~ElasticGeometryPool() noexcept;
    ElasticGeometryPool(const ElasticGeometryPool&) = delete;
    ElasticGeometryPool& operator=(const ElasticGeometryPool&) = delete;

    std::optional<GeometryAllocation> Allocate(uint32_t count, std::optional<GeometryRelocation>& relocation);
    std::optional<GeometryAllocation> TryAllocateInPage(uint32_t pageIndex, uint32_t count);
    bool TryShrinkSinglePage(std::optional<GeometryRelocation>& relocation);
    void TrimEmptyPages() noexcept;

    uint32_t GetStride() const noexcept;
    uint32_t GetPageSlots() const noexcept;
    uint32_t GetPageCount() const noexcept;
    uint32_t GetPageUsedElements(uint32_t pageIndex) const noexcept;
    uint32_t GetPageCapacityElements(uint32_t pageIndex) const noexcept;
    uint64_t GetCapacityBytes() const noexcept;
    uint64_t GetAllocatedBytes() const noexcept;
    uint64_t GetFreeBytes() const noexcept;

private:
    ElasticGeometryPool(
        radray::gpu::Device& device,
        uint32_t stride,
        uint32_t initialPageCapacity,
        uint32_t maxPageCapacity,
        uint32_t maxDeviceElements,
        radray::gpu::BufferUses usage,
        radray::string debugNamePrefix) noexcept;

    uint32_t ComputeGrowthCapacity(uint32_t baseCapacity, uint64_t minRequired) const noexcept;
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
