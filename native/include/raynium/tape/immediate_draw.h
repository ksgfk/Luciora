#pragma once

#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <span>
#include <type_traits>

#include <radray/inline_vector.h>
#include <radray/types.h>
#include <raynium/session/buffer_pool.h>
#include <raynium/session/frame_plan.h>
#include <raynium/session/frame_upload.h>
#include <raynium/tape/immediate_pipeline.h>

namespace raynium {
class ImmediateDraw final {
public:
    bool Decode(
        std::pmr::memory_resource& memory,
        std::span<const radray::byte> bytes,
        rn_renderer* owner,
        const RasterPassTargets& targets,
        const radray::Rect& area, ImmediatePipeline* selected = nullptr);
    bool Decode(
        std::pmr::memory_resource& memory,
        const rn_world_dynamic_draw& draw,
        rn_renderer* owner,
        const RasterPassTargets& targets,
        const radray::Rect& area, ImmediatePipeline* selected = nullptr);
    void Import(radray::RDGBuilder& graph, FrameTextureImports& imports);
    void Declare(radray::RDGRasterPassBuilder& pass) const;
    bool Prepare(radray::RDGPrepareContext& ctx, radray::gpu::TextureFormat depth);
    size_t BindingCount() const noexcept;
    bool Record(radray::gpu::GraphicsCommandEncoder& enc, ImmediatePassStateCache& cache) const noexcept;

private:
    using Binding = rn_world_binding;

    struct Resource {
        union {
            rn_buffer* Buffer{};
            const rn_texture* Texture;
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
}  // namespace raynium
