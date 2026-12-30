#pragma once

#include <array>
#include <cstddef>

#include "graph/resource_uploads.h"
#include "pipeline/luisa_pass.h"
#include "pipeline/raster_records.h"
#include <luciora/platform.h>
#include "shader/builtin_terrain_shaders.h"
#include "shader/titan_pipeline_shaders.h"
#include "program/immediate_pipeline.h"
#include "core/visible_scene.h"

namespace luciora {
enum class SemanticKind : uint32_t {
    None = 0,
    Rigid = 1,
    Particle = 2,
    // Value 3 (ExternalTerrain) is retired in Phase 0.2; ManagedTerrain (=4) and CrumblingOverlay (=5)
    // keep their binary wire values until Phase 1.1 ABI bump.
    ManagedTerrain = 4,
    CrumblingOverlay = 5
};
static_assert(static_cast<uint32_t>(SemanticKind::ManagedTerrain) == 4u &&
              static_cast<uint32_t>(SemanticKind::CrumblingOverlay) == 5u);

struct WorldDraw {
    uint32_t Opcode, Size, Domain, Layer;
    uint32_t Atlas, Light, Capabilities, Semantic;
    uint32_t Sky, Clouds, CloudsDepth, Water;
    float AlphaCutoff;
    uint32_t Overlay, Reserved0, Reserved1;

    constexpr uint32_t RawKind() const noexcept { return Semantic & 0xffu; }
    constexpr bool IsValidKind() const noexcept {
        const uint32_t kind = RawKind();
        return kind <= static_cast<uint32_t>(SemanticKind::CrumblingOverlay) && kind != 3u;
    }
    constexpr SemanticKind Kind() const noexcept { return static_cast<SemanticKind>(RawKind()); }
    constexpr uint32_t AlphaMode() const noexcept { return (Semantic >> 8) & 0xffu; }
};
static_assert(sizeof(WorldDraw) == 64);

struct WorldFrameContext {
    // Lut, LutWidth, and LutHeight are retired ABI placeholders (Phase 0.2): ignored and zeroed by Resolve()
    // without shifting the 104B WorldFrameContext / 368B CoreView byte offsets until Phase 1.1.
    luciora_gpu_texture *Block, *Lightmap, *Normal, *Specular, *Lut, *MainDepth;
    luciora_gpu_buffer* Materials;
    uint32_t LutWidth, LutHeight, MaterialCount, Capabilities, Takeover, AtlasSamplerFormat, TerrainFlags, Reserved;
    luciora_gpu_texture_sampling AtlasSampling;
    bool Resolve(luciora_gpu_renderer* owner);
};
static_assert(sizeof(WorldFrameContext) == 104);
static_assert(offsetof(WorldFrameContext, Lut) == 32 && offsetof(WorldFrameContext, MainDepth) == 40 &&
              offsetof(WorldFrameContext, Materials) == 48 && offsetof(WorldFrameContext, LutWidth) == 56 &&
              offsetof(WorldFrameContext, MaterialCount) == 64 && offsetof(WorldFrameContext, AtlasSampling) == 88);

struct TerrainLayerAtlasState {
    luciora_gpu_texture* Atlas{};
    luciora_gpu_texture_sampling Sampling{};
    uint32_t SamplerFormat{};
    bool ExtendedColor{};
};

class LuisaShaderRuntime;
class WorldRenderer;

struct PreparedTerrainDraw {
    radray::gpu::GraphicsPipelineState* Pso{};
    radray::gpu::ShaderParameterSet* SamplerSet{};
    radray::gpu::ShaderParameterSet* BindlessBufferSet{};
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

    enum class ClusterVertexInputMode : uint8_t {
        VisBuffer = 0,
        Forward = 1,
        Depth = 2,
    };

    static void MakeVertexInput(
        bool depthOnly,
        radray::vector<radray::gpu::VertexBufferLayout>& layouts,
        radray::vector<radray::gpu::VertexAttribute>& attributes);
    static void MakeClusterVertexInput(
        radray::vector<radray::gpu::VertexBufferLayout>& layouts,
        radray::vector<radray::gpu::VertexAttribute>& attributes,
        ClusterVertexInputMode mode = ClusterVertexInputMode::VisBuffer);

    void Import(radray::RDGBuilder& graph, FrameTextureImports& imports);
    template <class Builder>
    void Declare(Builder& pass) const;
    bool Prepare(radray::RDGPrepareContext& ctx, radray::gpu::TextureFormat depth) noexcept;
    bool PrepareInto(radray::RDGPrepareContext& ctx, const RasterPassTargets& targets,
                     radray::gpu::TextureFormat depth, PreparedTerrainDraw& out) const noexcept;
    bool Record(radray::gpu::GraphicsCommandEncoder& enc) const noexcept;
    bool RecordPrepared(radray::gpu::GraphicsCommandEncoder& enc, const PreparedTerrainDraw& prepared) const noexcept;

    [[nodiscard]] bool IsTranslucent() const noexcept;
    [[nodiscard]] bool IsTitan() const noexcept;
    [[nodiscard]] bool IsCutout() const noexcept;
    [[nodiscard]] bool IsExtendedColor() const noexcept;
    [[nodiscard]] radray::Rect Scissor() const noexcept;
    [[nodiscard]] uint32_t AtlasFilterMode() const noexcept;
    [[nodiscard]] luciora_gpu_texture_sampling AtlasSampling() const noexcept;
    [[nodiscard]] const Image& AtlasImage() const noexcept;
    [[nodiscard]] const Image& LightImage() const noexcept;
    [[nodiscard]] std::span<const shaders::TitanClusterInstanceData> TitanClusters() const noexcept;
    [[nodiscard]] std::span<const TerrainArgument> TitanArgs() const noexcept;
    [[nodiscard]] radray::RDGBufferHandle ArgumentsHandle() const noexcept;
    void Measure(luciora_gpu_frame_metrics& metrics) const;

private:
    friend class WorldRenderer;
    struct Range {
        uint32_t First, Count;
    };
    template <class BindPageFn>
    bool PrepareCustom(radray::RDGPrepareContext& ctx,
                       radray::gpu::GraphicsPipelineState* pso,
                       radray::gpu::ShaderParameterSet* samplerSet,
                       bool hasPushConstants,
                       std::array<uint32_t, 4> pushConstants,
                       BindPageFn&& bindPage,
                       PreparedTerrainDraw& out) const noexcept;
    uint64_t _planNs{};
    mutable uint64_t _recordNs{};
    std::span<Range> _ranges;
    std::span<FrustumBlock> _bounds;
    bool Create(std::pmr::memory_resource& memory, WorldRenderer& world, uint32_t layer);
    bool CreateResident(std::pmr::memory_resource& memory, WorldRenderer& world, uint32_t layer, uint32_t rotation);
    bool PackLayers(std::pmr::memory_resource& memory, WorldRenderer& world, uint32_t layer,
                    const luciora_world_view_desc& view, std::span<const VisibleLayer> sourceLayers,
                    bool trackBoundsForCull);
    void Cull(std::pmr::memory_resource& memory, const ManagedTerrain& source, uint32_t rotation);
    bool Upload(radray::RDGBuilder& graph);
    bool Depth(radray::RDGBuilder& graph, uint32_t view);
    WorldRenderer* _world{};
    shaders::TerrainVertexParameters _vertexParams{};
    shaders::TerrainPixelParameters _pixelParams{};
    LuisaProgramObject* _program{};
    Image _atlas{}, _light{};
    std::array<Image, 4> _background{};
    std::span<Batch> _batches;
    std::span<TerrainHeader> _headers;
    std::span<shaders::TitanClusterInstanceData> _titanClusters;
    std::span<TerrainArgument> _args;
    uint32_t _layer{};
    bool _depth{}, _ownsData{}, _cutout{}, _translucent{}, _slim{}, _titan{}, _uploaded{}, _graphSetup{};
    radray::RDGBufferHandle _instances, _arguments;
    LuisaGlobalAllocation _globals{};
    PreparedTerrainDraw _prepared{};
    radray::Rect _area{};
    radray::Rect _scissor{};
    const RasterPassTargets* _targets{};
    std::span<ManagedTerrain> _extra;
};

class WorldRenderer final {
public:
    const WorldFrameContext& Context() const noexcept;
    [[nodiscard]] const TerrainLayerAtlasState& LayerAtlasState(uint32_t layer) const noexcept;
    const luciora_world_view_desc& View() const noexcept;
    const luciora_environment_desc& Environment() const noexcept;
    bool HasEnvironment() const noexcept;
    std::span<const VisibleLayer> Layers() const noexcept;
    [[nodiscard]] const VisibleScene* RawScene() const noexcept;
    uint32_t DepthViews() const noexcept;
    bool Ordered() const noexcept;
    bool Complete() const noexcept;
    [[nodiscard]] bool HasResident360() const noexcept;
    // Appends packed TITAN_CLUSTER_SOA clusters into outClusters without clearing prior entries.
    // All internal temporaries use RAII containers on scratch; fails atomically without mutating outClusters.
    bool PackResidentClusters(std::pmr::memory_resource& scratch,
                              std::span<const VisibleLayer> sourceLayers,
                              bool extendedColor,
                              std::pmr::vector<shaders::TitanClusterInstanceData>& outClusters);
    [[nodiscard]] bool IsSectionFullyVisible(const luciora_terrain_section_desc& section) const noexcept;
    void RequireQuads(uint32_t count) noexcept;
    radray::RDGBufferHandle Indices() const noexcept;
    radray::RDGTextureHandle DepthTarget(radray::RDGBuilder& graph, uint32_t view, uint32_t width, uint32_t height);
    [[nodiscard]] radray::RDGTextureHandle DepthTargetHandle(uint32_t view) const noexcept;
    bool Capture(std::pmr::memory_resource& memory, std::span<const radray::byte> bytes, VisibleScene& scene, luciora_gpu_renderer* owner, LuisaShaderRuntime& luisa);
    bool Terrain(std::pmr::memory_resource& memory, const WorldDraw& mark, std::span<const radray::byte> bytes, luciora_gpu_renderer* owner, const RasterPassTargets& targets, radray::Rect area, ManagedTerrain*& result);
    bool ExtraDepthOnly(std::pmr::memory_resource& memory, uint32_t layer, const RasterPassTargets& targets, radray::Rect area, ManagedTerrain*& result);
    bool SetupGraph(radray::RDGBuilder& graph, FrameTextureImports& imports, ManagedTerrain& terrain, bool skipMainUpload = false);
    bool ImportIndices(radray::RDGBuilder& graph, radray::gpu::Device& device, radray::IntrusivePtr<radray::GpuBuffer>& resident, uint64_t& uploaded);
    [[nodiscard]] bool BindlessEnabled() const noexcept;
    [[nodiscard]] bool RgssEnabled() const noexcept;
    [[nodiscard]] bool WireframeEnabled() const noexcept;
    bool UploadBindless(radray::RDGBuilder& graph);
    [[nodiscard]] radray::RDGBufferHandle BindlessSlotTable() const noexcept;
    [[nodiscard]] radray::RDGBufferHandle BindlessBufferMeta() const noexcept;
    [[nodiscard]] uint32_t TerrainPageCount() const noexcept;
    [[nodiscard]] std::span<luciora_gpu_buffer* const> TerrainPageBuffers() const noexcept;
    [[nodiscard]] std::span<const radray::RDGBufferHandle> TerrainPageHandles() const noexcept;
    [[nodiscard]] LuisaBindlessInput TerrainBindlessInput() const noexcept;
    [[nodiscard]] radray::gpu::ShaderParameterSet* PrepareBindlessHeap(
        radray::RDGPrepareContext& ctx,
        radray::gpu::BindingGroupLayout* layout) const noexcept;

private:
    friend class ManagedTerrain;
    struct Resource {
        uint64_t Id;
        luciora_gpu_buffer* Buffer;
    };
    struct BindlessHeapCacheEntry {
        radray::gpu::BindingGroupLayout* Layout{};
        radray::gpu::ShaderParameterSet* Set{};
    };
    static bool ValidateResourceSlice(void* userData, luciora_resource_id id, uint64_t offset, uint64_t size, bool indexBuffer) noexcept;
    static bool ValidateResourceLive(void* userData, luciora_resource_id id, bool indexBuffer) noexcept;
    uint32_t ResourceIndex(uint64_t id) const noexcept;
    uint32_t RegisterTerrainPage(uint32_t resourceIndex) noexcept;
    bool RegisterResident360Pages() noexcept;
    const VisibleScene* _scene{};
    std::span<uint32_t> _resourceSlots;
    std::span<const Resource> _resources;
    std::span<uint32_t> _terrainPageSlots;
    std::span<luciora_gpu_buffer*> _terrainPages;
    std::span<radray::RDGBufferHandle> _terrainPageHandles;
    uint32_t _terrainPageCount{};
    radray::RDGBufferHandle _bindlessSlotTable{};
    radray::RDGBufferHandle _bindlessBufferMeta{};
    mutable std::array<BindlessHeapCacheEntry, 4> _bindlessHeapCache{};
    mutable uint32_t _bindlessHeapCacheCount{};
    bool _bindless{}, _bindlessUploaded{}, _residentPagesRegistered{};
    std::span<const VisibleLayer> _layers;
    luciora_world_view_desc _view{};
    luciora_environment_desc _environment{};
    bool _hasEnvironment{};
    WorldFrameContext _context{};
    std::array<TerrainLayerAtlasState, LUCIORA_LAYER_COUNT> _layerAtlasState{};
    radray::RDGTextureHandle _depthTargets[4]{};
    LuisaShaderRuntime* _luisa{};
    radray::RDGBufferHandle _indices;
    uint32_t _maxQuads{};
    int64_t _now{}, _fade{};
    bool _ordered{}, _rgss{}, _wireframe{};
    uint32_t _drawn{}, _views{};
};

// Moves packed clusters into RDG upload passes chunked at <= 2 MiB so StagingBufferPool
// never allocates exact-size oversized buffers and temporary scratch memory is freed during FillUploads.
void UploadClusterBufferChunked(
    radray::RDGBuilder& graph,
    std::pmr::memory_resource& scratch,
    radray::RDGBufferHandle dst,
    std::pmr::vector<shaders::TitanClusterInstanceData>&& clusters);
}  // namespace luciora
