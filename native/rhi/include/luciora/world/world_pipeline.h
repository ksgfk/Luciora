#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string_view>
#include <luciora/gpu.h>
#include <luciora/pipeline/immediate_pass.h>
#include <radray/runtime/rdg.h>

namespace luciora {
enum class CanvasMode : uint32_t {
    LdrPassthrough = LUCIORA_GPU_CANVAS_LDR,
    LinearHdrReactive = LUCIORA_GPU_CANVAS_LINEAR_REACTIVE
};

struct WorldCanvas {
    luciora_gpu_texture* Mirror{};
    luciora_gpu_texture* Depth{};
    RasterPassPlan::LocalColor* Colors{};
    size_t First{};
};

struct WorldNode {
    uint32_t Domain, Capabilities;
    RasterPassPlan* Pass;
    ManagedTerrain* Terrain;
    ImmediateDraw* Draw;
    bool Linear, PostWorld;
};

// The slot owns all spans. Nodes retain draw order even when stages share one tiled pass.
struct CompiledWorldFrame {
    size_t Begin{}, End{};
    WorldCanvas Canvas;
    WorldRenderer* Scene{};
    std::span<const WorldNode> Nodes;
    std::array<uint32_t, 5> DomainCapabilities{};
    std::span<const InstanceBatch* const> Rigid, Particles;
    std::array<ManagedTerrain*, 2> Terrain{};
    std::span<const VisibleLayer> Layers;
};

struct WorldGraph {
    radray::RDGBuilder& Graph;
    FrameTextureImports& Imports;
    RhiPipelineLibrary& Shaders;
    radray::RDGBufferHandle Instances;
    std::function<bool(size_t, size_t)> Emit;
    radray::RDGTextureHandle Display;
};

class WorldPipeline {
public:
    virtual ~WorldPipeline() = default;
    static const WorldPipeline* Find(std::string_view id) noexcept;
    bool Configure(std::string_view json) const noexcept;
    virtual CanvasMode Mode() const noexcept = 0;
    virtual bool SetupGraph(WorldGraph& graph, const CompiledWorldFrame& frame) const = 0;
};
}  // namespace luciora
