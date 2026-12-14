#pragma once

#include <luciora/graph/urp_lighting.h>
#include <luciora/graph/resource_uploads.h>
#include <luciora/pipeline/immediate_pass.h>
#include <luciora/scene/mesh_pass.h>
#include <luciora/pipeline/kernel_pass.h>
#include <luciora/pipeline/world_draw_list.h>

namespace luciora {
// The batch owns the tables until RDG preparation completes. Geometry and queue ranges are frozen in the slot.
struct CompiledWorldInput {
    lc_world_frame_desc Frame{};
    WorldDrawList Draws;
    std::span<const InstancedGeometryFeature> Geometry;
    std::span<TerrainView> Views;
    lc_renderer* Owner{};
    std::pmr::memory_resource* Memory{};

    static CompiledWorldInput* Compile(const lc_world_frame_desc& frame, lc_renderer* owner, std::pmr::memory_resource& memory,
                                       std::span<TerrainView> views, const StaticGeometryRegistry& geometry, const TerrainResidency& terrain,
                                       size_t uploadBytes, std::pmr::vector<radray::gpu::DrawIndexedIndirectArguments>& arguments,
                                       bool canIndirect, uint32_t indirectLimit);
    void Measure(lc_frame_metrics& metrics) const;
};

// The mirror is externally readable at each world boundary. Writes invalidate its retained linear image.
struct WorldOutput {
    const lc_texture* Mirror{};
    radray::RDGTextureHandle Scene{}, Display{}, Ui{}, Exposure{};
    void Invalidate(const lc_texture* destination) noexcept;
};
struct WorldGraphResources {
    const FrameTimestamps& Timestamps;
    radray::RDGBufferHandle Instances{}, Indirect{};
    const lc_texture* Presented{};
    float Headroom{1.f};
    const lc_world_state* View{};
    WorldOutput Output{};
    struct LightingSnapshot {
        const lc_texture* Target;
        const lc_world_state* Camera;
        WorldLightingBindings Bindings;
        uint32_t FrameIndex;
    };
    const LightingSnapshot* Lighting{};
};

enum class TranslucencyMode : uint32_t { Auto,
                                         TiledOit,
                                         SortedForward };
enum class TonemapOperator : uint32_t { Agx,
                                        Aces,
                                        Neutral };

enum class UrpDebugView : uint32_t {
    Off,
    Albedo,
    Normal,
    RoughnessF0,
    MotionVectors,
    ReactiveMask,
    ClusteredLights,
    Gtao,
    BentNormal,
    Ssgi,
    Ssr,
    WaterMask,
    HiZ,
    Froxels,
    Shadows,
    WaterDepth,
    SkyLight,
    BlockLight
};

struct RendererConfig {
    UrpDebugView DebugView{};
    float RenderScale{1.f};
    float ExposureEv{};
    float AmbientOcclusion{1.f};
    float IndirectLight{1.f};
    float LightShafts{1.f};
    float Bloom{1.f};
    uint32_t ShadowResolution{UrpLighting::kShadowResolution};
    uint32_t LocalShadows{2};
    bool ColoredShadows{true};
    bool AutoExposure{true};
    bool AntiAliasing{true};
    bool TemporalAntiAliasing{true};
    bool WaterReflections{true};
    bool WaterRefraction{true};
    bool SurfaceReflections{true};
    bool SoftParticles{true};
    bool HeatHaze{true};
    bool LensEffects{true};
    float Sharpness{.48f};
    bool ContactShadows{true};
    bool WaterInteractions{true};
    bool TerrainOcclusion{true};
    TranslucencyMode Translucency{};
    TonemapOperator Tonemap{};
    bool RequiresRebuild(const RendererConfig& other) const noexcept;
    static std::optional<RendererConfig> Parse(std::string_view id, std::string_view json);
};

class UrpEffects;

class WorldRenderer {
public:
    virtual ~WorldRenderer() = default;
    virtual std::string_view Id() const noexcept = 0;
    virtual bool SupportsHdrScene() const noexcept = 0;
    virtual bool RecordWorld(radray::RDGBuilder& graph, FrameTextureImports& imports, const CompiledWorldInput& input,
                             WorldGraphResources& resources) = 0;

    MeshPassResources& Mesh() const noexcept;
    SrpShaderLibrary& Shaders() const noexcept;
    const RendererConfig& Config() const noexcept;
    void Configure(const RendererConfig& config) noexcept;

protected:
    struct Resources {
        radray::unique_ptr<SrpShaderLibrary> Library;
        radray::unique_ptr<MeshPassResources> Mesh;
        static std::optional<Resources> Create(radray::DeviceContext& device, SrpShaderLibrary& session, bool urp);
    };
    WorldRenderer(Resources resources, const RendererConfig& config);
    bool RecordGeometry(radray::RDGBuilder& graph, FrameTextureImports& imports, const CompiledWorldInput& input,
                        WorldGraphResources& resources, RasterPassPlan::Target& color, RasterPassPlan::Target& depth,
                        radray::Rect area, UrpEffects* effects = nullptr);

private:
    Resources _resources;
    RendererConfig _config;

protected:
    SrpShaderLibrary& _library;

private:
    radray::array<float, 16> _previous{};
    uint32_t _frameIndex{};
    radray::map<std::pair<radray::gpu::TextureFormat, radray::gpu::TextureFormat>,
                radray::shared_ptr<const radray::gpu::TiledPassLayout>>
        _oit;
};

// Each call records directly into the caller's graph. No intermediate list of raster passes.
class WorldDraws final {
public:
    WorldDraws(radray::RDGBuilder& graph, FrameTextureImports& imports, const CompiledWorldInput& input,
               WorldGraphResources& resources, radray::Rect area, bool urp);
    static lc_world_rect ScaleRect(lc_world_rect rect, uint32_t outputWidth, uint32_t outputHeight, uint32_t width, uint32_t height);
    bool MapScissor(lc_world_rect& scissor) const;
    bool Has(uint32_t queue) const noexcept;
    bool Queue(RasterPassPlan& pass, uint32_t queue, uint32_t phaseOffset = 0);
    enum class TerrainOutput { Color,
                               Attributes,
                               Water };
    bool Terrain(RasterPassPlan& pass, TerrainPass stage, TerrainOutput output = TerrainOutput::Color);
    RasterPassPlan* Begin(std::string_view name, RasterPassPlan::Target color, const RasterPassPlan::Target* depth = nullptr);
    void Record(RasterPassPlan& pass);
    void FinishStage(RasterPassPlan& pass);
    RasterPassPlan::LocalColor* Local(radray::gpu::TextureFormat format,
                                      radray::gpu::TextureUses usage, bool memoryless = false);
    const CompiledWorldInput& Input;
    radray::RDGBuilder& Graph;
    FrameTextureImports& Imports;
    WorldGraphResources& Shared;
    radray::Rect Area;
    uint32_t Width, Height;
    const bool Urp;
    radray::array<radray::RDGBufferHandle, 3> TerrainArguments{};

private:
    bool SetViewport(const lc_world_rect& next);
    const uint32_t _outputWidth, _outputHeight;
    lc_world_rect _viewport{};
    std::pmr::vector<RasterOp> _draws;
};
}  // namespace luciora
