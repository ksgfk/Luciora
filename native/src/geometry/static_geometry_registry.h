#pragma once

#include <cstdint>
#include <span>
#include <type_traits>

#include <radray/runtime/frame_slot.h>
#include <radray/runtime/gpu_device.h>
#include <radray/types.h>
#include "geometry/geometry_pool.h"
#include "graph/resource_uploads.h"

namespace luciora {
struct StaticMesh {
    GeometryAllocation Geometry;
    uint32_t IndexCount{};
};
static_assert(std::is_nothrow_destructible_v<StaticMesh>);

class StaticGeometryRegistry final {
public:
    static constexpr uint32_t kModelVertexStride = 24;
    static constexpr int32_t kParticleUnitQuadId = 1;
    static constexpr int32_t kShadowUnitQuadId = 2;
    static constexpr int32_t kFirstUserId = 16;
    static constexpr uint32_t kMaxModelVertices = 1048576;

    static bool Create(radray::gpu::Device& device, uint64_t maxBufferSize, radray::unique_ptr<StaticGeometryRegistry>& out);
    ~StaticGeometryRegistry() noexcept = default;
    StaticGeometryRegistry(const StaticGeometryRegistry&) = delete;
    StaticGeometryRegistry& operator=(const StaticGeometryRegistry&) = delete;

    bool Upsert(int32_t meshId, std::span<const radray::byte> vertices, uint32_t vertexCount, uint32_t indexCount, uint32_t& outPageId);
    bool Remove(int32_t meshId);
    const StaticMesh* Find(int32_t meshId) const noexcept;
    bool HasPending() const noexcept;
    bool HasUploads() const noexcept;
    void RetireGeometry(radray::FrameSlot& slot);
    void FlushPending(radray::FrameSlot& slot, radray::vector<PendingBufferUpload>& uploads);
    void MeasureGeometry(luciora_gpu_frame_metrics& metrics) const noexcept;
    void BeginSlot();

private:
    explicit StaticGeometryRegistry(radray::unique_ptr<PagedGeometryPool> vertices) noexcept;
    bool Store(int32_t meshId, std::span<const radray::byte> vertices, uint32_t vertexCount, uint32_t indexCount, uint32_t& outPageId);

    radray::unique_ptr<PagedGeometryPool> _vertices;
    radray::vector<StaticMesh> _meshes;
    radray::vector<PendingBufferUpload> _pendingUploads;
    radray::vector<GeometryAllocation> _retired;
};
}  // namespace luciora
