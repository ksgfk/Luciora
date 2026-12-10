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
#include <luciora/shader/immediate_pipeline.h>

namespace luciora {
class ImmediateDraw final {
public:
    bool Decode(
        std::pmr::memory_resource& memory,
        std::span<const radray::byte> bytes,
        lc_renderer* owner,
        const RasterPassTargets& targets,
        const radray::Rect& area, ImmediatePipeline* selected = nullptr);
    bool Decode(
        std::pmr::memory_resource& memory,
        const lc_world_dynamic_draw& draw,
        lc_renderer* owner,
        const RasterPassTargets& targets,
        const radray::Rect& area, ImmediatePipeline* selected = nullptr);
    bool PrepareLinearWorld() const;
    void SelectLinearWorld();
    bool WritesDepth() const noexcept;
    OverlayBlend OverlayMode() const noexcept;
    bool Samples(const lc_texture* texture) const noexcept;
    ImmediateDraw* Clone(const RasterPassTargets& targets) const;
    void Import(radray::RDGBuilder& graph, FrameTextureImports& imports);
    void Declare(radray::RDGRasterPassBuilder& pass) const;
    bool Prepare(radray::RDGPrepareContext& ctx, radray::gpu::TextureFormat depth);
    size_t BindingCount() const noexcept;
    bool Record(radray::gpu::GraphicsCommandEncoder& enc, ImmediatePassStateCache& cache) const noexcept;

private:
    using Binding = lc_world_binding;

    struct Resource {
        union {
            lc_buffer* Buffer{};
            const lc_texture* Texture;
        };
        union {
            radray::RDGBufferHandle BufferHandle{};
            radray::RDGTextureHandle ImageHandle;
        };
        uint8_t Kind{};
    };
    static_assert(sizeof(Resource) == 16 && std::is_trivially_destructible_v<Resource>);

    static Binding ReadBinding(const radray::byte* base, size_t index) noexcept;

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
    radray::RDGBufferHandle _worldView;
    std::span<radray::gpu::ShaderParameterSet*> _drawBaseSets;
};
}  // namespace luciora
