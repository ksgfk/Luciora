#pragma once

#include <cstdint>
#include <memory_resource>
#include <span>
#include <string_view>

#include <luciora/pipeline/immediate_draw.h>
#include <luciora/graph/resource_uploads.h>
#include <luciora/scene/terrain_feature.h>
#include <luciora/graph/timestamp_queries.h>
#include <luciora/scene/world_features.h>

namespace luciora {
using RasterOp = FrameOp<uint32_t, ImmediateDraw, TerrainFeature, InstancedGeometryFeature, radray::Rect>;

class RasterPassPlan final {
public:
    struct TargetView {
        const lc_texture* Texture{};
        uint32_t Mip{}, Layer{};
        bool ClearsTexture{};
    };
    TargetView Color(uint32_t slot) const noexcept;
    TargetView Depth() const noexcept;
    static RasterPassPlan* Decode(
        std::pmr::memory_resource& memory,
        std::span<const radray::byte> record,
        lc_renderer* owner,
        uint32_t maxColors, bool world = false);
    struct LocalColor {
        radray::gpu::TextureDescriptor Descriptor;
        radray::RDGTextureHandle Handle;
    };
    struct Target {
        lc_world_target View{};
        uint32_t Clear{};
        radray::gpu::ColorClearValue Value{};
        const LocalColor* Local{};
    };
    static RasterPassPlan* Create(
        std::pmr::memory_resource& memory, lc_renderer* owner, radray::Rect area,
        std::span<const Target> colors, const Target* depth, bool world, std::string_view name = "RenderPearl raster pass", bool linearWorld = false);
    bool TryFoldClear(const lc_texture* texture, uint32_t mip, uint32_t layer, const radray::gpu::ColorClearValue& value) noexcept;
    bool WritesColor(const lc_texture* texture) const noexcept;
    uint32_t ColorCount() const noexcept;
    bool Samples(const lc_texture* texture) const noexcept;
    bool RetargetViewModel(LocalColor& scene);
    bool CanReplayOverlay() const noexcept;
    void ReplayOverlay(radray::RDGBuilder& graph, FrameTextureImports& imports, const FrameTimestamps& timestamps,
                       SrpShaderLibrary& shaders, LocalColor& world, LocalColor& ui);
    void LoadAttachments() noexcept;
    bool AddDraw(
        std::pmr::memory_resource& memory,
        std::pmr::vector<RasterOp>& ops,
        std::span<const radray::byte> bytes,
        lc_renderer* owner, ImmediatePipeline* selected = nullptr);
    bool AddDraw(
        std::pmr::memory_resource& memory, std::pmr::vector<RasterOp>& ops,
        const lc_world_dynamic_draw& draw, lc_renderer* owner, ImmediatePipeline* selected = nullptr);
    bool AddTerrain(
        std::pmr::memory_resource& memory, std::pmr::vector<RasterOp>& ops, const lc_world_terrain& terrain,
        uint32_t stage, std::span<const lc_world_target> inputs, std::span<TerrainView> views, lc_renderer* owner);
    bool AddInstancedGeometry(
        std::pmr::memory_resource& memory, std::pmr::vector<RasterOp>& ops, const lc_world_instance_batch& batch,
        std::span<const radray::byte> instanceUploads, std::pmr::vector<radray::gpu::DrawIndexedIndirectArguments>& indirectArgs,
        bool canIndirect, uint32_t indirectLimit, lc_renderer* owner, const StaticGeometryRegistry& staticGeometry,
        const TerrainResidency& terrain, ImmediatePipeline* selected = nullptr);
    void Measure(lc_frame_metrics& metrics) const;
    void WriteTimestamp(std::pmr::vector<RasterOp>& ops, uint32_t physicalIndex);
    void Finish(std::pmr::memory_resource& memory, const std::pmr::vector<RasterOp>& ops);
    void Replay(
        radray::RDGBuilder& graph,
        FrameTextureImports& imports,
        const FrameTimestamps& timestamps,
        radray::RDGBufferHandle instanceBuffer,
        radray::RDGBufferHandle geometryIndirectBuffer);

private:
    struct Attachment {
        const lc_texture* Texture{};
        radray::RDGTextureHandle Handle;
        uint32_t Mip{};
        uint32_t Layer{};
        bool Clear{};
        radray::gpu::ColorClearValue Value{};
        const LocalColor* Local{};
    };

    void AddTerrainFeature(TerrainFeature& feature, std::pmr::vector<RasterOp>& ops);
    void AddInstanceFeature(InstancedGeometryFeature& decoded, std::pmr::vector<RasterOp>& ops);

    std::pmr::memory_resource* _memory{};
    std::string_view _name;
    radray::Rect _area{};
    uint32_t _width{};
    uint32_t _height{};
    std::span<Attachment> _colors;
    RasterPassTargets _targets;
    Attachment _depth;
    std::span<RasterOp> _commands;
    bool _viewModel{};
    bool _needInstanceBuffer{};
    bool _needGeometryIndirect{};
    bool _containsTimestamp{};
};
}  // namespace luciora
