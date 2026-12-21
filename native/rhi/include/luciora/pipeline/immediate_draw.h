#pragma once

#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <span>
#include <type_traits>

#include <radray/inline_vector.h>
#include <radray/types.h>
#include <luciora/graph/buffer_pool.h>
#include <luciora/graph/frame_plan.h>
#include <luciora/graph/frame_upload.h>
#include <luciora/graph/world_view_globals.h>
#include <luciora/shader/immediate_pipeline.h>

namespace luciora {
class StaticGeometryRegistry;
class ImmediateDraw final {
public:
    bool Decode(
        std::pmr::memory_resource& memory,
        std::span<const radray::byte> bytes,
        luciora_gpu_renderer* owner,
        const RasterPassTargets& targets,
        const radray::Rect& area, ImmediatePipeline* selected = nullptr);
    bool Decode(
        std::pmr::memory_resource& memory,
        const luciora_gpu_world_dynamic_draw& draw,
        luciora_gpu_renderer* owner,
        const RasterPassTargets& targets,
        const radray::Rect& area, ImmediatePipeline* selected = nullptr);
    void ReuseBindings(std::span<ImmediateDraw*, 64> table) noexcept;
    void MeasureInstances(luciora_gpu_frame_metrics& metrics) const noexcept;
    bool BindInstances(const StaticGeometryRegistry& geometry, uint64_t bytes);
    void Import(radray::RDGBuilder& graph, FrameTextureImports& imports, radray::RDGBufferHandle instances = {});
    template <class Builder>
    void Declare(Builder& pass) const;
    bool Prepare(radray::RDGPrepareContext& ctx, radray::gpu::TextureFormat depth);
    size_t BindingCount() const noexcept;
    bool Record(radray::gpu::GraphicsCommandEncoder& enc, ImmediatePassStateCache& cache) const noexcept;
    bool Record(radray::gpu::GraphicsCommandEncoder& enc, ImmediatePassStateCache& cache, const radray::Rect& scissor, std::span<const radray::byte> push) const noexcept;

private:
    using Binding = luciora_gpu_world_binding;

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
    bool _instanced{}, _particle{};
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
    WorldViewInputs _worldView;
    std::span<radray::gpu::ShaderParameterSet*> _drawBaseSets;
};
}  // namespace luciora
