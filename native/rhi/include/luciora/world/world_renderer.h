#pragma once

#include <luciora/platform.h>
#include <luciora/world/visible_scene.h>
#include <luciora/pipeline/immediate_draw.h>
#include <luciora/graph/resource_uploads.h>

namespace luciora {
struct WorldDraw {
    uint32_t Opcode, Size, Domain, Layer, Atlas, Light;
};
static_assert(sizeof(WorldDraw) == 24);

class WorldRenderer;
class ManagedTerrain final {
public:
    void Import(radray::RDGBuilder& graph, FrameTextureImports& imports);
    template <class Builder>
    void Declare(Builder& pass) const;
    bool Prepare(radray::RDGPrepareContext& ctx, radray::gpu::TextureFormat depth) noexcept;
    bool Record(radray::gpu::GraphicsCommandEncoder& enc) const noexcept;
    void Measure(luciora_gpu_frame_metrics& metrics) const;

private:
    friend class WorldRenderer;
    struct Parameters {
        float Projection[16], Rotation[16];
        int32_t Camera[3];
        float Cutoff;
        float Fraction[3], Padding;
        float Color[4], Fog[4], Pixel[2], Shrink[2];
    };
    struct Image {
        luciora_gpu_texture* Texture{};
        radray::RDGTextureHandle Handle;
        luciora_gpu_world_binding Binding;
    };
    struct Batch {
        luciora_gpu_buffer* Arena{};
        luciora_gpu_buffer* Tags{};
        uint32_t First{}, Count{}, Start{}, Items{};
        uint32_t GeometrySource{}, DataSource{};
        radray::RDGBufferHandle Geometry, Data;
        radray::gpu::ShaderParameterSet* Set{};
        radray::gpu::VertexBufferBinding Vertex;
    };
    struct Range {
        uint32_t First, Count;
    };
    static constexpr size_t kPages = 24;
    struct Page {
        luciora_gpu_buffer* Buffer{};
        radray::RDGBufferHandle Handle;
    };
    std::array<Page, kPages> _pages{};
    size_t _pageCount{};
    uint64_t _planNs{};
    mutable uint64_t _recordNs{};
    std::span<Range> _ranges;
    std::span<FrustumBlock> _bounds;
    bool Create(std::pmr::memory_resource& memory, WorldRenderer& world, uint32_t layer);
    void Cull(std::pmr::memory_resource& memory, const ManagedTerrain& source);
    void Upload(radray::RDGBuilder& graph);
    bool Depth(radray::RDGBuilder& graph);
    WorldRenderer* _world{};
    Parameters _params{};
    Image _atlas{}, _light{};
    std::span<Batch> _batches;
    std::span<TerrainHeader> _headers;
    std::span<TerrainArgument> _args;
    bool _compact{}, _depth{}, _indexed{}, _cutout{};
    radray::RDGBufferHandle _instances, _arguments, _constants, _dummy;
    radray::RDGBufferSlice _indirect;
    radray::gpu::VertexBufferBinding _instanceView;
    radray::gpu::IndexBufferView _indexView{};
    radray::gpu::GraphicsPipelineState* _pso{};
    radray::gpu::ShaderParameterSet* _view{};
    radray::Rect _area{};
    const RasterPassTargets* _targets{};
    std::span<ManagedTerrain> _extra;
};

class WorldRenderer final {
public:
    bool Capture(std::pmr::memory_resource& memory, std::span<const radray::byte> bytes, VisibleScene& scene, luciora_gpu_renderer* owner, SrpShaderLibrary& shaders);
    bool Terrain(std::pmr::memory_resource& memory, const WorldDraw& mark, std::span<const radray::byte> bytes, luciora_gpu_renderer* owner, const RasterPassTargets& targets, radray::Rect area, ManagedTerrain*& result);
    bool SetupGraph(radray::RDGBuilder& graph, ManagedTerrain& terrain);
    bool ImportIndices(radray::RDGBuilder& graph, radray::gpu::Device& device, radray::IntrusivePtr<radray::GpuBuffer>& resident, uint64_t& uploaded);

private:
    friend class ManagedTerrain;
    struct Resource {
        uint64_t Id;
        luciora_gpu_buffer* Buffer;
    };
    uint32_t ResourceIndex(uint64_t id) const noexcept;
    std::span<uint32_t> _resourceSlots;
    std::span<const Resource> _resources;
    std::span<const VisibleLayer> _layers;
    luciora_world_view_desc _view{};
    SrpShaderLibrary* _shaders{};
    radray::RDGBufferHandle _indices;
    uint32_t _maxQuads{};
    uint32_t _drawn{}, _views{};
    bool _indexed{};
};
}  // namespace luciora
