#pragma once
#include <array>
#include <luciora/shader/builtin_terrain_shaders.h>

#include <luciora/platform.h>
#include <luciora/world/visible_scene.h>
#include <luciora/pipeline/raster_records.h>
#include <luciora/shader/immediate_pipeline.h>
#include <luciora/graph/resource_uploads.h>

namespace luciora {
enum class SemanticKind : uint32_t {
    None = 0,
    Rigid = 1,
    Particle = 2,
    ExternalTerrain = 3,
    ManagedTerrain = 4
};

struct WorldDraw {
    uint32_t Opcode, Size, Domain, Layer;
    uint32_t Atlas, Light, Capabilities, Semantic;
    uint32_t Sky, Clouds, CloudsDepth, Water;
    float AlphaCutoff;
    uint32_t Overlay, Reserved0, Reserved1;

    constexpr SemanticKind Kind() const noexcept { return static_cast<SemanticKind>(Semantic & 0xffu); }
    constexpr uint32_t AlphaMode() const noexcept { return (Semantic >> 8) & 0xffu; }
};
static_assert(sizeof(WorldDraw) == 64);

struct WorldFrameContext {
    luciora_gpu_texture *Block, *Lightmap, *Normal, *Specular, *Lut;
    luciora_gpu_buffer* Materials;
    uint32_t LutWidth, LutHeight, MaterialCount, Capabilities, Takeover, Reserved;
    bool Resolve(luciora_gpu_renderer* owner);
};
static_assert(sizeof(WorldFrameContext) == 72);

class WorldRenderer;
class SrpMaterialPass;
struct TerrainExtraBinding {
    std::string_view Name;
    radray::RDGTextureHandle Texture{};
    radray::RDGBufferHandle Buffer{};
    radray::gpu::Sampler* Sampler{};
    radray::RDGTextureViewDescriptor View{};
    uint32_t Stride{};
};

struct PreparedTerrainDraw {
    radray::gpu::GraphicsPipelineState* Pso{};
    radray::array<radray::gpu::ShaderParameterSet*, kRasterBindingGroups> ViewSets{};
    uint32_t HeapGroup{UINT32_MAX};
    radray::gpu::VertexBufferBinding InstanceView{};
    radray::gpu::IndexBufferView IndexView{};
    radray::RDGBufferSlice Indirect{};
    std::span<radray::gpu::ShaderParameterSet*> BatchSets;
    std::span<radray::gpu::IndexBufferView> BatchIndices;
};

class ManagedTerrain final {
public:
    void Import(radray::RDGBuilder& graph, FrameTextureImports& imports);
    template <class Builder>
    void Declare(Builder& pass) const;
    bool Prepare(radray::RDGPrepareContext& ctx, radray::gpu::TextureFormat depth) noexcept;
    bool PrepareWithTargets(radray::RDGPrepareContext& ctx, const RasterPassTargets& targets, radray::gpu::TextureFormat depth,
                            const SrpMaterialPass* shaderOverride = nullptr,
                            std::span<const TerrainExtraBinding> extraBindings = {}) noexcept;
    bool PrepareInto(radray::RDGPrepareContext& ctx, const RasterPassTargets& targets, radray::gpu::TextureFormat depth,
                     PreparedTerrainDraw& out, const SrpMaterialPass* shaderOverride = nullptr,
                     std::span<const TerrainExtraBinding> extraBindings = {}) const noexcept;
    bool Record(radray::gpu::GraphicsCommandEncoder& enc) const noexcept;
    bool RecordWithPass(radray::gpu::GraphicsCommandEncoder& enc, const SrpMaterialPass* shaderOverride = nullptr) const noexcept;
    bool RecordPrepared(radray::gpu::GraphicsCommandEncoder& enc, const PreparedTerrainDraw& prepared) const noexcept;
    void SetTargetFormats(const RasterPassTargets& targets, radray::Rect area) noexcept;
    bool IsCutout() const noexcept;
    bool IsTranslucent() const noexcept;
    uint32_t Layer() const noexcept;
    void Measure(luciora_gpu_frame_metrics& metrics) const;

private:
    friend class WorldRenderer;
    using Parameters = compiler::TerrainParameters;
    struct Image {
        luciora_gpu_texture* Texture{};
        radray::RDGTextureHandle Handle;
        wire::Binding Binding;
    };
    struct Batch {
        luciora_gpu_buffer* Arena{};
        luciora_gpu_buffer* IndexArena{};
        uint32_t IndexStride{};
        radray::RDGBufferHandle Indices;
        uint32_t First{}, Count{}, Start{}, Items{};
        radray::RDGBufferHandle Data;
    };
    struct Range {
        uint32_t First, Count;
    };
    uint64_t _planNs{};
    mutable uint64_t _recordNs{};
    std::span<Range> _ranges;
    std::span<FrustumBlock> _bounds;
    bool Create(std::pmr::memory_resource& memory, WorldRenderer& world, uint32_t layer);
    void Cull(std::pmr::memory_resource& memory, const ManagedTerrain& source, uint32_t rotation);
    void Upload(radray::RDGBuilder& graph);
    bool Depth(radray::RDGBuilder& graph, uint32_t view);
    WorldRenderer* _world{};
    Parameters _params{};
    Image _atlas{}, _light{};
    std::array<Image, 4> _background{};
    std::span<Batch> _batches;
    std::span<TerrainHeader> _headers;
    std::span<TerrainArgument> _args;
    uint32_t _layer{};
    bool _depth{}, _cutout{}, _translucent{}, _uploaded{};
    radray::RDGBufferHandle _instances, _arguments, _constants;
    PreparedTerrainDraw _prepared{};
    radray::Rect _area{};
    const RasterPassTargets* _targets{};
    std::span<ManagedTerrain> _extra;
};

class WorldRenderer final {
public:
    const WorldFrameContext& Context() const noexcept;
    const luciora_world_view_desc& View() const noexcept;
    const luciora_environment_desc& Environment() const noexcept;
    bool HasEnvironment() const noexcept;
    std::span<const VisibleLayer> Layers() const noexcept;
    uint32_t DepthViews() const noexcept;
    bool Ordered() const noexcept;
    bool Complete() const noexcept;
    void RequireQuads(uint32_t count) noexcept;
    radray::RDGBufferHandle Indices() const noexcept;
    radray::RDGTextureHandle DepthTarget(radray::RDGBuilder& graph, uint32_t view, uint32_t width, uint32_t height);
    bool Capture(std::pmr::memory_resource& memory, std::span<const radray::byte> bytes, VisibleScene& scene, luciora_gpu_renderer* owner, RhiPipelineLibrary& shaders);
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
    luciora_environment_desc _environment{};
    bool _hasEnvironment{};
    WorldFrameContext _context{};
    radray::RDGTextureHandle _depthTargets[4]{};
    RhiPipelineLibrary* _shaders{};
    radray::RDGBufferHandle _indices;
    uint32_t _maxQuads{};
    int64_t _now{}, _fade{};
    bool _ordered{}, _rgss{};
    uint32_t _drawn{}, _views{};
};
}  // namespace luciora
