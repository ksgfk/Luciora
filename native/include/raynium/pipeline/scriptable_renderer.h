#pragma once

#include <memory_resource>
#include <span>
#include <string_view>

#include <raynium/pipeline/frame_blackboard.h>
#include <raynium/pipeline/world_draw_list.h>

namespace raynium {
struct WorldDrawContext {
    rn_renderer* Owner;
    std::pmr::memory_resource& Memory;
    std::pmr::memory_resource& Scratch;
    std::span<TerrainView> Views;
    const StaticGeometryRegistry& StaticGeometry;
    const TerrainResidency& Terrain;
    std::span<const radray::byte> InstanceUploads;
    std::pmr::vector<radray::gpu::DrawIndexedIndirectArguments>& IndirectArguments;
    bool CanDrawIndirect;
    uint32_t IndirectLimit, MaxColors;
};

class WorldRenderPlan final {
public:
    void Measure(rn_frame_metrics& metrics) const;
    void BuildGraph(radray::RDGBuilder& graph, FrameTextureImports& imports, const FrameTimestamps& timestamps,
                    radray::RDGBufferHandle instances, radray::RDGBufferHandle indirect);

    const rn_world_state* View{};
    std::span<RasterPassPlan*> Passes;
};

class ScriptableRenderer {
public:
    constexpr ScriptableRenderer() = default;
    constexpr virtual ~ScriptableRenderer() = default;
    virtual WorldRenderPlan* Prepare(const rn_world_frame_desc& frame, const WorldDrawContext& context) const = 0;
};

class WorldRendererRegistry final {
public:
    WorldRendererRegistry();
    bool SetActive(std::string_view id);
    const ScriptableRenderer& Active() const noexcept;
    bool UsesUrp() const noexcept;

private:
    const ScriptableRenderer* _active;
};

class WorldPassBuilder final {
public:
    using Target = RasterPassPlan::Target;
    WorldPassBuilder(const rn_world_frame_desc& frame, const WorldDrawContext& context, const WorldDrawList& list);
    RasterPassPlan* Begin(std::string_view name, std::span<const Target> colors, const Target* depth = nullptr);
    RasterPassPlan* Begin(std::string_view name, Target color, const Target* depth = nullptr);
    void End(RasterPassPlan& pass);
    bool HasQueue(uint32_t queue) const noexcept;
    bool QueueWritesDepth(uint32_t queue) const noexcept;
    bool AddQueue(RasterPassPlan& pass, uint32_t queue, const FilteringSettings& filter = {});
    bool AddTerrain(RasterPassPlan& pass, TerrainPass stage, std::span<const rn_world_target> inputs = {});
    bool CanAttachDepth(const rn_world_helpers::Pass& helper, const Target& depth) const noexcept;
    bool AddFullscreen(RasterPassPlan& pass, const rn_world_helpers::Pass& helper);
    bool ClearAndSky();
    WorldRenderPlan* Finish();

    const FrameBlackboard Targets;

private:
    const rn_world_frame_desc& _frame;
    const WorldDrawContext& _context;
    radray::Rect _area;
    const WorldDrawList& _list;
    std::pmr::vector<RasterPassPlan*> _passes;
    std::pmr::vector<RasterOp> _draws;
};
}  // namespace raynium
