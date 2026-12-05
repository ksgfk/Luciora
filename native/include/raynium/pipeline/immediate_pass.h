#pragma once

#include <cstdint>
#include <memory_resource>
#include <span>
#include <string_view>

#include <raynium/pipeline/immediate_draw.h>
#include <raynium/graph/resource_uploads.h>
#include <raynium/scene/terrain_feature.h>
#include <raynium/graph/timestamp_queries.h>
#include <raynium/scene/world_features.h>

namespace raynium {
using RasterOp = FrameOp<uint32_t, ImmediateDraw, TerrainFeature, InstancedGeometryFeature>;

class RasterPassPlan final {
public:
    struct TargetView {
        const rn_texture* Texture{};
        uint32_t Mip{}, Layer{};
    };
    TargetView Color(uint32_t slot) const noexcept;
    TargetView Depth() const noexcept;
    static RasterPassPlan* Decode(
        std::pmr::memory_resource& memory,
        std::span<const radray::byte> record,
        rn_renderer* owner,
        uint32_t maxColors, bool world = false);
    struct Target {
        rn_world_target View{};
        uint32_t Clear{};
        radray::gpu::ColorClearValue Value{};
    };
    static RasterPassPlan* Create(
        std::pmr::memory_resource& memory, rn_renderer* owner, radray::Rect area,
        std::span<const Target> colors, const Target* depth, bool world, std::string_view name = "RenderPearl raster pass");
    bool TryFoldClear(const rn_texture* texture, uint32_t mip, uint32_t layer, const radray::gpu::ColorClearValue& value) noexcept;
    bool HasClear() const noexcept;
    void LoadAttachments() noexcept;
    bool AddDraw(
        std::pmr::memory_resource& memory,
        std::pmr::vector<RasterOp>& ops,
        std::span<const radray::byte> bytes,
        rn_renderer* owner, ImmediatePipeline* selected = nullptr);
    bool AddDraw(
        std::pmr::memory_resource& memory, std::pmr::vector<RasterOp>& ops,
        const rn_world_dynamic_draw& draw, rn_renderer* owner, ImmediatePipeline* selected = nullptr);
    bool AddTerrain(
        std::pmr::memory_resource& memory, std::pmr::vector<RasterOp>& ops, const rn_world_terrain& terrain,
        uint32_t stage, std::span<const rn_world_target> inputs, std::span<TerrainView> views, rn_renderer* owner);
    bool AddInstancedGeometry(
        std::pmr::memory_resource& memory, std::pmr::vector<RasterOp>& ops, const rn_world_instance_batch& batch,
        std::span<const radray::byte> instanceUploads, std::pmr::vector<radray::gpu::DrawIndexedIndirectArguments>& indirectArgs,
        bool canIndirect, uint32_t indirectLimit, rn_renderer* owner, const StaticGeometryRegistry& staticGeometry,
        const TerrainResidency& terrain, ImmediatePipeline* selected = nullptr);
    void Measure(rn_frame_metrics& metrics) const;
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
        const rn_texture* Texture{};
        radray::RDGTextureHandle Handle;
        uint32_t Mip{};
        uint32_t Layer{};
        bool Clear{};
        radray::gpu::ColorClearValue Value{};
    };

    void AddTerrainFeature(TerrainFeature& feature, std::pmr::vector<RasterOp>& ops);
    void AddInstanceFeature(InstancedGeometryFeature& decoded, std::pmr::vector<RasterOp>& ops);

    std::string_view _name;
    radray::Rect _area{};
    uint32_t _width{};
    uint32_t _height{};
    std::span<Attachment> _colors;
    RasterPassTargets _targets;
    Attachment _depth;
    std::span<RasterOp> _commands;
    const radray::VertexBufferPool* _terrainVertices{};
    const radray::VertexBufferPool* _translucentVertices{};
    const radray::VertexBufferPool* _staticVertices{};
    const radray::IndexBufferPool* _narrowIndices{};
    const radray::VertexBufferPool* _compactVertices{};
    const radray::IndexBufferPool* _quadIndices{};
    const radray::IndexBufferPool* _translucentIndices{};
    bool _needInstanceBuffer{};
    bool _needGeometryIndirect{};
    bool _containsTimestamp{};
};
}  // namespace raynium
