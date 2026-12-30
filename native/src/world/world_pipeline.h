#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string_view>
#include <luciora/gpu.h>
#include "pipeline/immediate_pass.h"
#include <radray/memory.h>
#include <radray/runtime/rdg.h>

namespace luciora {
class LuisaShaderRuntime;
enum class CanvasMode : uint32_t {
    LdrPassthrough = LUCIORA_GPU_CANVAS_LDR,
    LinearHdrReactive = LUCIORA_GPU_CANVAS_LINEAR_REACTIVE
};

enum class TransparencyModel : uint32_t {
    Passthrough = LUCIORA_GPU_TRANSPARENCY_PASSTHROUGH,
    VanillaOrdered = LUCIORA_GPU_TRANSPARENCY_VANILLA_ORDERED,
    Physical = LUCIORA_GPU_TRANSPARENCY_PHYSICAL
};

struct TranslucencyRequirements {
    TransparencyModel Model{TransparencyModel::Passthrough};
};

// External boundary handed to WorldPipeline; all intermediate RDG targets belong to the pipeline.
struct WorldCanvas {
    luciora_gpu_texture* Mirror{};
    luciora_gpu_texture* Depth{};
    size_t First{};
    uint32_t Width{};
    uint32_t Height{};
    bool Claimable{};
    bool ClearColor{};
    bool ClearDepth{};
    radray::gpu::ColorClearValue ColorClearValue{};
    float DepthClearValue{};
};

struct WorldNode {
    uint32_t Domain{};
    uint32_t Capabilities{};
    RasterPassPlan* Pass{};
    ManagedTerrain* Terrain{};
    ImmediateDraw* Draw{};
    size_t CommandIndex{};
    SemanticKind Semantic{SemanticKind::None};
    uint8_t AlphaMode{};
    bool ClaimedCanvas{};
    bool HasViewport{};
    radray::Rect Viewport{};
    uint32_t TimestampIndex{UINT32_MAX};
    uint32_t AtlasRoute{UINT32_MAX};
    uint32_t LightRoute{UINT32_MAX};
    uint32_t OverlayRoute{UINT32_MAX};
    float AlphaCutoff{0.0f};
};

// True only for claimed-canvas CrumblingOverlay immediate draws safe for read-only opaque depth testing.
bool IsCrumblingOverlayNode(const WorldNode& node) noexcept;

// The slot owns all spans. Nodes retain draw order even when stages share one tiled pass.
struct CompiledWorldFrame {
    size_t Begin{}, End{};
    WorldCanvas Canvas;
    WorldRenderer* Scene{};
    std::span<const WorldNode> Nodes;
    std::array<uint32_t, 5> DomainCapabilities{};
    std::span<const InstanceBatch* const> Rigid, Particles;
    std::array<ManagedTerrain*, LUCIORA_LAYER_COUNT> Terrain{};
    uint32_t SynthesizedTerrainMask{};
    std::span<const VisibleLayer> Layers;
    // Set when a tiled render pass inside the explicit World phase (Phase == 1) targets the
    // world main canvas/depth (or binds a depth attachment when no explicit world targets exist).
    // Private offscreen tiled passes disjoint from world main targets do not set this flag.
    bool HasWorldTiledPass{};

    constexpr bool HasClaimableCanvas() const noexcept { return Canvas.Claimable && Canvas.Mirror && Canvas.Depth; }
    [[nodiscard]] bool UsesImprovedTransparency() const noexcept;
};

struct WorldGraph {
    radray::RDGBuilder& Graph;
    FrameTextureImports& Imports;
    LuisaShaderRuntime& Luisa;
    radray::RDGBufferHandle Instances;
    std::function<bool(size_t, size_t)> Emit;
    std::function<bool(size_t, size_t)> EmitSideEffects;
    radray::RDGTextureHandle Display;
    const FrameTimestamps* Timestamps{};
    std::function<size_t(const RasterPassPlan*, size_t)> PassCommandIndex{};
    std::function<bool(size_t, size_t)> HasSideEffects{};
    std::function<bool(const ImmediateDraw&, size_t, size_t)> HasInterveningWrite{};
};

class WorldPipeline {
public:
    virtual ~WorldPipeline() = default;
    static radray::unique_ptr<WorldPipeline> Create(std::string_view id);
    virtual bool Configure(std::string_view json);
    virtual void OnActivate() noexcept;
    virtual void OnDeactivate() noexcept;
    virtual TranslucencyRequirements Translucency() const noexcept;
    virtual CanvasMode Mode() const noexcept = 0;
    virtual bool SetupGraph(WorldGraph& graph, const CompiledWorldFrame& frame) = 0;
    // Invoked after RDG compile/prepare/record/submit succeeds to commit pending history cursors.
    virtual void CommitFrameState() noexcept;
    // Invoked when SetupGraph/prepare/record/submit fails or aborts before GPU submission.
    virtual void RollbackFrameState() noexcept;
};
}  // namespace luciora
