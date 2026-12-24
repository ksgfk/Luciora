#pragma once

#include <array>
#include <functional>

#include <luciora/graph/resource_uploads.h>
#include <luciora/pipeline/luisa_pass.h>
#include <luciora/pipeline/raster_records.h>
#include <luciora/platform.h>
#include <luciora/shader/builtin_terrain_shaders.h>
#include <luciora/shader/immediate_pipeline.h>
#include <luciora/world/visible_scene.h>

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

class LuisaShaderRuntime;
class WorldRenderer;

struct PreparedTerrainDraw {
    radray::gpu::GraphicsPipelineState* Pso{};
    radray::gpu::ShaderParameterSet* SamplerSet{};
    bool HasPushConstants{};
    std::array<uint32_t, 4> PushConstants{};
    radray::gpu::VertexBufferBinding InstanceView{};
    radray::gpu::IndexBufferView IndexView{};
    radray::RDGBufferSlice Indirect{};
    std::span<radray::gpu::ShaderParameterSet*> BatchSets;
    std::span<radray::gpu::IndexBufferView> BatchIndices;
};

class ManagedTerrain final {
public:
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
    using BindPageFn = std::function<radray::gpu::ShaderParameterSet*(size_t pageIndex, radray::RDGBufferHandle heapBuffer)>;

    static void MakeVertexInput(
        bool depthOnly,
        radray::vector<radray::gpu::VertexBufferLayout>& layouts,
        radray::vector<radray::gpu::VertexAttribute>& attributes);

    void Import(radray::RDGBuilder& graph, FrameTextureImports& imports);
    template <class Builder>
    void Declare(Builder& pass) const;
    bool Prepare(radray::RDGPrepareContext& ctx, radray::gpu::TextureFormat depth) noexcept;
    bool PrepareInto(radray::RDGPrepareContext& ctx, const RasterPassTargets& targets,
                     radray::gpu::TextureFormat depth, PreparedTerrainDraw& out) const noexcept;
    bool PrepareCustom(radray::RDGPrepareContext& ctx,
                       radray::gpu::GraphicsPipelineState* pso,
                       radray::gpu::ShaderParameterSet* samplerSet,
                       bool hasPushConstants,
                       std::array<uint32_t, 4> pushConstants,
                       const BindPageFn& bindPage,
                       PreparedTerrainDraw& out) const noexcept;
    bool Record(radray::gpu::GraphicsCommandEncoder& enc) const noexcept;
    bool RecordPrepared(radray::gpu::GraphicsCommandEncoder& enc, const PreparedTerrainDraw& prepared) const noexcept;
    void SetTargetFormats(const RasterPassTargets& targets, radray::Rect area) noexcept;

    [[nodiscard]] const Parameters& GetParameters() const noexcept;
    [[nodiscard]] radray::RDGBufferHandle InstancesBuffer() const noexcept;
    [[nodiscard]] radray::RDGBufferHandle SharedQuadIndices() const noexcept;
    [[nodiscard]] radray::RDGBufferHandle IndirectBuffer() const noexcept;
    [[nodiscard]] const Image& Atlas() const noexcept;
    [[nodiscard]] const Image& Lightmap() const noexcept;
    [[nodiscard]] const Image& Background(size_t index) const noexcept;
    [[nodiscard]] std::span<const Batch> Batches() const noexcept;
    [[nodiscard]] bool IsCutout() const noexcept;
    [[nodiscard]] bool IsTranslucent() const noexcept;
    [[nodiscard]] uint32_t Layer() const noexcept;
    void Measure(luciora_gpu_frame_metrics& metrics) const;

private:
    friend class WorldRenderer;
    struct Range {
        uint32_t First, Count;
    };
    uint64_t _planNs{};
    mutable uint64_t _recordNs{};
    std::span<Range> _ranges;
    std::span<FrustumBlock> _bounds;
    bool Create(std::pmr::memory_resource& memory, WorldRenderer& world, uint32_t layer);
    void Cull(std::pmr::memory_resource& memory, const ManagedTerrain& source, uint32_t rotation);
    bool Upload(radray::RDGBuilder& graph);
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
    radray::RDGBufferHandle _instances, _arguments;
    LuisaGlobalAllocation _globals{};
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
    bool Capture(std::pmr::memory_resource& memory, std::span<const radray::byte> bytes, VisibleScene& scene, luciora_gpu_renderer* owner, LuisaShaderRuntime& luisa);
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
    LuisaShaderRuntime* _luisa{};
    radray::RDGBufferHandle _indices;
    uint32_t _maxQuads{};
    int64_t _now{}, _fade{};
    bool _ordered{}, _rgss{};
    uint32_t _drawn{}, _views{};
};
}  // namespace luciora
