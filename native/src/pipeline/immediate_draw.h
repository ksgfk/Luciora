#pragma once

#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <span>
#include <type_traits>

#include <radray/types.h>
#include "graph/frame_plan.h"
#include "graph/frame_upload.h"
#include "pipeline/raster_records.h"
#include "program/immediate_pipeline.h"

namespace luciora {
class StaticGeometryRegistry;
struct InstanceBatch {
    radray::GpuBuffer* Mesh;
    uint64_t MeshOffset, MeshBytes, InstanceOffset, InstanceBytes;
    uint32_t IndexCount, Count, Stride, Capabilities;
};

class ImmediateDraw final {
public:
    bool Decode(
        std::pmr::memory_resource& memory,
        std::span<const radray::byte> bytes,
        luciora_gpu_renderer* owner,
        const RasterPassTargets& targets,
        const radray::Rect& area,
        const StaticGeometryRegistry& geometry,
        uint64_t instanceBytes, uint32_t capabilities);
    void ReuseBindings(std::span<ImmediateDraw*, 64> table) noexcept;
    const InstanceBatch* Instances() const noexcept;
    struct TextureRouteInfo {
        const luciora_gpu_texture* Texture{};
        luciora_gpu_texture_sampling Sampling{};
        uint32_t Format{};
    };
    bool FindTextureRoute(uint32_t route, TextureRouteInfo& out) const noexcept;
    [[nodiscard]] bool ReadsBufferRange(const luciora_gpu_buffer* buffer, uint64_t offset, uint64_t size) const noexcept;
    [[nodiscard]] bool ReadsTexture(const luciora_gpu_texture* texture) const noexcept;
    radray::Rect Scissor() const noexcept;
    const RasterPipelineState* PipelineState() const noexcept;
    void MeasureInstances(luciora_gpu_frame_metrics& metrics) const noexcept;
    void Import(radray::RDGBuilder& graph, FrameTextureImports& imports, radray::RDGBufferHandle instances = {});
    template <class Builder>
    void Declare(Builder& pass) const;
    bool Prepare(radray::RDGPrepareContext& ctx, radray::gpu::TextureFormat depth);
    size_t BindingCount() const noexcept;
    uint32_t Kind() const noexcept;
    uint32_t DrawCount() const noexcept;
    uint32_t InstanceCount() const noexcept;
    bool Record(radray::gpu::GraphicsCommandEncoder& enc, ImmediatePassStateCache& cache) const noexcept;

private:
    using Binding = wire::Binding;

    struct Resource {
        union {
            luciora_gpu_buffer* Buffer{};
            const luciora_gpu_texture* Texture;
        };
        union {
            radray::RDGBufferHandle BufferHandle{};
            radray::RDGTextureHandle ImageHandle;
        };
        uint8_t Kind{};
    };
    static_assert(sizeof(Resource) == 16 && std::is_trivially_destructible_v<Resource>);

    static Binding ReadBinding(const radray::byte* base, size_t index) noexcept;

    const ImmediateDraw* _preparedBy{};
    InstanceBatch* _batch{};
    bool _particle{};
    bool _hasIndirect{};
    radray::GpuBuffer* _meshPage{};
    uint64_t _meshOffset{}, _meshBytes{};
    uint64_t _argumentOffset{};
    const RasterPassTargets* _targets{};
    ImmediatePipeline* _pipeline{};
    std::pmr::memory_resource* _planMemory{};
    const radray::byte* _bindingBytes{};
    std::span<Resource> _resources;
    std::span<const radray::byte> _push;
    radray::Rect _scissor{};
    uint32_t _kind{};
    uint32_t _count{};
    uint32_t _instances{};
    uint32_t _first{};
    uint32_t _firstInstance{};
    int32_t _base{};
    radray::gpu::GraphicsPipelineState* _pso{};
    radray::array<radray::gpu::ShaderParameterSet*, kRasterBindingGroups> _sets{};
    std::span<radray::gpu::VertexBufferBinding> _vertices;
    radray::gpu::IndexBufferView _indices{};
    radray::RDGBufferSlice _indirect{};
    radray::RDGBufferHandle _fan;
    radray::RDGBufferHandle _drawBases;
    radray::RDGBufferHandle _pointParams, _emptyPointIndices;
    uint64_t _storageAlignment{4};
    uint32_t _drawBaseOffset{};
    std::span<radray::gpu::ShaderParameterSet*> _drawBaseSets;
};
}  // namespace luciora
