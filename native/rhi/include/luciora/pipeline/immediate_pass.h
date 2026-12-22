#pragma once
#include <luciora/world/world_renderer.h>

#include <cstdint>
#include <memory_resource>
#include <span>
#include <string_view>

#include <luciora/pipeline/immediate_draw.h>
#include <luciora/graph/resource_uploads.h>
#include <luciora/geometry/terrain_feature.h>
#include <luciora/graph/timestamp_queries.h>
#include <luciora/geometry/world_features.h>

namespace luciora {
using RasterOp = FrameOp<uint32_t, ImmediateDraw, ManagedTerrain, TerrainFeature, InstancedGeometryFeature, radray::Rect>;

class RasterPassPlan final {
public:
    RasterPassPlan* ContinueDomain(std::pmr::memory_resource& memory, uint32_t domain) const;
    void Domain(uint32_t domain);
    bool AddManaged(std::pmr::memory_resource& memory, std::pmr::vector<RasterOp>& ops, WorldRenderer& world, const WorldDraw& mark, std::span<const radray::byte> bytes, luciora_gpu_renderer* owner);
    struct TargetView {
        const luciora_gpu_texture* Texture{};
        uint32_t Mip{}, Layer{};
        bool ClearsTexture{};
    };
    TargetView Color(uint32_t slot) const noexcept;
    TargetView Depth() const noexcept;
    struct LocalColor {
        radray::gpu::TextureDescriptor Descriptor;
        radray::RDGTextureHandle Handle;
    };
    static RasterPassPlan* Decode(
        std::pmr::memory_resource& memory,
        std::span<const radray::byte> record,
        luciora_gpu_renderer* owner,
        uint32_t maxColors, bool world, std::string_view name, LocalColor* canvas = nullptr);
    struct Target {
        luciora_gpu_world_target View{};
        uint32_t Clear{};
        radray::gpu::ColorClearValue Value{};
        LocalColor* Local{};
    };
    static RasterPassPlan* Create(
        std::pmr::memory_resource& memory, luciora_gpu_renderer* owner, radray::Rect area,
        std::span<const Target> colors, const Target* depth, bool world, std::string_view name = "RenderPearl raster pass");
    bool TryFoldClear(const luciora_gpu_texture* texture, uint32_t mip, uint32_t layer, const radray::gpu::ColorClearValue& value) noexcept;
    bool WritesColor(const luciora_gpu_texture* texture) const noexcept;
    bool AddDraw(
        std::pmr::memory_resource& memory,
        std::pmr::vector<RasterOp>& ops,
        std::span<const radray::byte> bytes,
        luciora_gpu_renderer* owner, ImmediatePipeline* selected = nullptr);
    bool AddDraw(
        std::pmr::memory_resource& memory, std::pmr::vector<RasterOp>& ops,
        const luciora_gpu_world_dynamic_draw& draw, luciora_gpu_renderer* owner, ImmediatePipeline* selected = nullptr);
    bool AddTerrain(
        std::pmr::memory_resource& memory, std::pmr::vector<RasterOp>& ops, const luciora_gpu_world_terrain& terrain,
        uint32_t stage, std::span<TerrainView> views, luciora_gpu_renderer* owner, ImmediatePipeline* selected, radray::RDGBufferHandle indirect = {});
    bool AddInstancedGeometry(
        std::pmr::memory_resource& memory, std::pmr::vector<RasterOp>& ops, const luciora_gpu_world_instance_batch& batch, const InstancedGeometryFeature& geometry, luciora_gpu_renderer* owner, ImmediatePipeline* selected = nullptr);
    void Measure(luciora_gpu_frame_metrics& metrics) const;
    void WriteTimestamp(std::pmr::vector<RasterOp>& ops, uint32_t physicalIndex);
    void Finish(std::pmr::memory_resource& memory, const std::pmr::vector<RasterOp>& ops);
    // All tiles share a prepared draw list. Only the viewport, scissor and projection constants differ.
    struct AtlasTile {
        radray::Rect Area;
        radray::array<uint32_t, 4> Constants;
    };
    void Replay(
        radray::RDGBuilder& graph,
        FrameTextureImports& imports,
        const FrameTimestamps& timestamps,
        radray::RDGBufferHandle instanceBuffer,
        radray::RDGBufferHandle geometryIndirectBuffer,
        std::span<const AtlasTile> tiles = {});

private:
    friend class TiledRasterPlan;
    struct StageData {
        RasterPassPlan* Pass;
        const FrameTimestamps* Queries;
        std::span<const AtlasTile> Tiles{};
    };
    static bool RecordAtlas(const StageData& data, radray::RDGRasterPassContext& context) noexcept;
    static bool Record(const StageData& data, radray::RDGRasterPassContext& context) noexcept;
    static bool Prepare(StageData& data, radray::RDGPrepareContext& ctx) noexcept;
    void ImportResources(radray::RDGBuilder& graph, FrameTextureImports& imports, radray::RDGBufferHandle instanceBuffer,
                         radray::RDGBufferHandle geometryIndirectBuffer);
    template <class Builder>
    void Declare(Builder& pass, radray::RDGBufferHandle instanceBuffer, radray::RDGBufferHandle geometryIndirectBuffer);
    struct Attachment {
        const luciora_gpu_texture* Texture{};
        radray::RDGTextureHandle Handle;
        uint32_t Mip{};
        uint32_t Layer{};
        bool Clear{};
        radray::gpu::ColorClearValue Value{};
        LocalColor* Local{};
    };

    void AddTerrainFeature(TerrainFeature& feature, std::pmr::vector<RasterOp>& ops);
    void AddInstanceFeature(InstancedGeometryFeature& decoded, std::pmr::vector<RasterOp>& ops);

    std::string_view _name;
    radray::Rect _area{};
    uint32_t _width{};
    uint32_t _height{};
    std::span<Attachment> _colors;
    uint32_t _domainMask{};
    RasterPassTargets _targets;
    Attachment _depth;
    std::span<RasterOp> _commands;
    bool _needInstanceBuffer{};
    bool _needGeometryIndirect{};
    bool _containsTimestamp{};
};

class KernelPass;
class TiledRasterPlan final {
public:
    static TiledRasterPlan* Decode(radray::FrameSlot& slot, std::pmr::memory_resource& memory,
                                   std::span<const radray::byte> record, luciora_gpu_renderer* owner, uint32_t maxColors, std::string_view name, bool managed);
    static TiledRasterPlan* Create(radray::FrameSlot& slot, std::pmr::memory_resource& memory, luciora_gpu_renderer* owner, radray::Rect area,
                                   const radray::shared_ptr<const radray::gpu::TiledPassLayout>& layout,
                                   std::span<const RasterPassPlan::Target> attachments, std::string_view name,
                                   std::span<const std::string_view> stageNames = {}, bool world = false);
    bool Replay(radray::RDGBuilder& graph, FrameTextureImports& imports, const FrameTimestamps& timestamps,
                radray::RDGBufferHandle instanceBuffer, radray::RDGBufferHandle geometryIndirectBuffer, std::span<const std::span<KernelPass>> kernels = {});
    bool WritesColor(const luciora_gpu_texture* texture) const noexcept;
    std::span<RasterPassPlan*> Stages;

private:
    std::string_view _name;
    std::span<RasterPassPlan::Attachment> _attachments;
};
}  // namespace luciora
