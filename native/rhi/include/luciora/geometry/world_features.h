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
#include <luciora/geometry/static_geometry_registry.h>
#include <luciora/geometry/terrain_residency.h>

namespace luciora {
class ShaderResourceBindings final {
public:
    using Binding = luciora_gpu_world_binding;
    static_assert(sizeof(Binding) == 48);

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

    bool Decode(
        std::pmr::memory_resource& memory,
        luciora_gpu_pipeline* pipelineId,
        const radray::Rect& scissorRect,
        uint32_t bindingCount,
        uint32_t pushBytes,
        std::span<const radray::byte> bindingSpan,
        std::span<const radray::byte> pushData,
        luciora_gpu_renderer* owner,
        const RasterPassTargets& targets,
        const radray::Rect& area, ImmediatePipeline* selected = nullptr);
    void Import(radray::RDGBuilder& graph, FrameTextureImports& imports);
    template <class Builder>
    void Declare(Builder& pass) const;
    bool Prepare(radray::RDGPrepareContext& ctx, radray::gpu::TextureFormat depth,
                 radray::RDGBufferHandle terrainFrame = {}, radray::RDGBufferHandle originalQuads = {}, radray::RDGBufferHandle packedTerrain = {});
    bool Bind(radray::gpu::GraphicsCommandEncoder& enc, ImmediatePassStateCache& cache) const noexcept;
    bool Bind(radray::gpu::GraphicsCommandEncoder& enc, ImmediatePassStateCache& cache, const radray::Rect& scissor, std::span<const radray::byte> push) const noexcept;
    size_t BindingCount() const noexcept;

    const RasterPassTargets* Targets{};
    ImmediatePipeline* Pipeline{};
    const radray::byte* BindingBytes{};
    std::span<Resource> Resources;
    std::span<const radray::byte> Push;
    radray::Rect Scissor{};
    WorldViewInputs WorldView;
    radray::gpu::GraphicsPipelineState* Pso{};
    radray::array<radray::gpu::ShaderParameterSet*, kRasterBindingGroups> Sets{};
};

class InstancedGeometryFeature final {
public:
    struct WireRun {
        int32_t MeshId{};
        uint32_t FirstInstance{};
        uint32_t InstanceCount{};
        uint32_t Reserved{};
    };

    bool Decode(
        std::pmr::memory_resource& memory,
        const luciora_gpu_world_instance_batch& batch, luciora_gpu_renderer* owner, const RasterPassTargets& targets,
        const radray::Rect& area, ImmediatePipeline* selected = nullptr);
    bool DecodeRuns(
        std::pmr::memory_resource& memory,
        std::span<const radray::byte> runs,
        uint32_t instanceCount,
        uint32_t stride,
        uint64_t offset,
        uint64_t uploadSize,
        std::span<const radray::gpu::VertexBufferLayout> layouts,
        const StaticGeometryRegistry& geometry,
        const QuadIndexBinding& quadIndices,
        std::pmr::vector<radray::gpu::DrawIndexedIndirectArguments>& indirectArgs,
        bool canIndirect,
        uint32_t indirectLimit);
    void Import(
        radray::RDGBuilder& graph,
        FrameTextureImports& imports,
        radray::RDGBufferHandle instanceBuffer,
        radray::RDGBufferHandle indirectBuffer);
    template <class Builder>
    void Declare(Builder& pass) const;
    bool Prepare(radray::RDGPrepareContext& ctx, radray::gpu::TextureFormat depth);
    bool Record(radray::gpu::GraphicsCommandEncoder& enc, ImmediatePassStateCache& cache) const noexcept;
    bool Record(radray::gpu::GraphicsCommandEncoder& enc, ImmediatePassStateCache& cache, const radray::Rect& scissor, std::span<const radray::byte> push) const noexcept;
    bool UsesIndirect() const noexcept;
    size_t DrawCount() const noexcept;
    size_t BindingCount() const noexcept;

private:
    struct Batch {
        radray::GpuBuffer* VertexGpuBuffer{};
        radray::gpu::Buffer* VertexBuffer{};
        uint64_t VertexBufferSize{};
        uint32_t FirstVertexOrArgOffset{};
        uint32_t IndexCountOrArgCount{};
        uint32_t FirstInstance{};
        uint32_t InstanceCount{};
        bool Indirect{};
    };

    ShaderResourceBindings _shader;
    std::span<Batch> _batches;
    std::pmr::memory_resource* _planMemory{};
    radray::GpuBuffer* _quadIndexGpuBuffer{};
    std::span<radray::RDGBufferHandle> _vertexReads;
    radray::RDGBufferHandle _quadIndexRead;
    radray::gpu::IndexBufferView _indexView{};
    uint32_t _quadFirstIndex{};
    uint32_t _indirectLimit{1};
    bool _usesIndirect{};
    uint64_t _uploadOffset{};
    uint64_t _instanceBytes{};
    radray::RDGBufferHandle _instanceBuffer;
    radray::RDGBufferHandle _indirectBuffer;
    radray::RDGBufferSlice _instanceSlice{};
    radray::RDGBufferSlice _indirectSlice{};
};
static_assert(std::is_trivially_destructible_v<InstancedGeometryFeature>);
}  // namespace luciora
