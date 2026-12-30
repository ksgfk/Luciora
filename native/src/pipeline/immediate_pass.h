#pragma once
#include "world/world_renderer.h"

#include <cstdint>
#include <memory_resource>
#include <span>
#include <string_view>

#include "pipeline/immediate_draw.h"
#include "graph/resource_uploads.h"
#include "pipeline/raster_records.h"
#include "graph/timestamp_queries.h"

namespace luciora {
using RasterOp = FrameOp<uint32_t, ImmediateDraw, ManagedTerrain, radray::Rect>;

class RasterPassPlan final {
public:
    RasterPassPlan* ContinueDomain(std::pmr::memory_resource& memory, uint32_t domain, bool terrain) const;
    void Domain(uint32_t domain);
    radray::Rect Area() const noexcept;
    bool HasDepth() const noexcept;
    const luciora_gpu_texture* DepthTexture() const noexcept;
    const RasterPassTargets& Targets() const noexcept;
    bool AddManaged(std::pmr::memory_resource& memory, std::pmr::vector<RasterOp>& ops, WorldRenderer& world, const WorldDraw& mark, std::span<const radray::byte> bytes, luciora_gpu_renderer* owner);
    struct LocalColor {
        radray::gpu::TextureDescriptor Descriptor;
        radray::RDGTextureHandle Handle;
    };
    static RasterPassPlan* Decode(
        std::pmr::memory_resource& memory,
        std::span<const radray::byte> record,
        luciora_gpu_renderer* owner,
        uint32_t maxColors, std::string_view name);
    static RasterPassPlan* DecodeClaimed(
        std::pmr::memory_resource& memory,
        std::span<const radray::byte> record,
        luciora_gpu_renderer* owner,
        uint32_t maxColors, std::string_view name,
        std::span<const radray::gpu::TextureFormat> drawFormats);
    void SetClaimed(bool claimed) noexcept;
    bool IsClaimed() const noexcept;
    bool HasColorClear() const noexcept;
    radray::gpu::ColorClearValue ColorClearValue() const noexcept;
    bool HasDepthClear() const noexcept;
    float DepthClearValue() const noexcept;
    struct Target {
        wire::Target View{};
        uint32_t Clear{};
        radray::gpu::ColorClearValue Value{};
        LocalColor* Local{};
    };
    static RasterPassPlan* Create(
        std::pmr::memory_resource& memory, luciora_gpu_renderer* owner, radray::Rect area,
        std::span<const Target> colors, const Target* depth, std::string_view name);
    bool TryFoldClear(const luciora_gpu_texture* texture, uint32_t mip, uint32_t layer, const radray::gpu::ColorClearValue& value) noexcept;
    bool WritesColor(const luciora_gpu_texture* texture) const noexcept;
    bool WritesAnyTextureOf(const ImmediateDraw& draw) const noexcept;
    bool AddDraw(
        std::pmr::memory_resource& memory,
        std::pmr::vector<RasterOp>& ops,
        std::span<const radray::byte> bytes,
        luciora_gpu_renderer* owner,
        const StaticGeometryRegistry& geometry,
        uint64_t instanceBytes, uint32_t capabilities);
    void Measure(luciora_gpu_frame_metrics& metrics) const;
    void WriteTimestamp(std::pmr::vector<RasterOp>& ops, uint32_t physicalIndex);
    void Finish(std::pmr::memory_resource& memory, const std::pmr::vector<RasterOp>& ops);
    void Replay(
        radray::RDGBuilder& graph,
        FrameTextureImports& imports,
        const FrameTimestamps& timestamps,
        radray::RDGBufferHandle instanceBuffer);

private:
    friend class TiledRasterPlan;
    struct StageData {
        RasterPassPlan* Pass;
        const FrameTimestamps* Queries;
    };
    static bool Record(const StageData& data, radray::RDGRasterPassContext& context) noexcept;
    static bool Prepare(StageData& data, radray::RDGPrepareContext& ctx) noexcept;
    void ImportResources(radray::RDGBuilder& graph, FrameTextureImports& imports, radray::RDGBufferHandle instanceBuffer);
    template <class Builder>
    void Declare(Builder& pass);
    struct Attachment {
        const luciora_gpu_texture* Texture{};
        radray::RDGTextureHandle Handle;
        uint32_t Mip{};
        uint32_t Layer{};
        bool Clear{};
        radray::gpu::ColorClearValue Value{};
        LocalColor* Local{};
    };

    std::string_view _name;
    radray::Rect _area{};
    uint32_t _width{};
    uint32_t _height{};
    std::span<Attachment> _colors;
    uint32_t _domainMask{};
    RasterPassTargets _targets;
    Attachment _depth;
    std::span<RasterOp> _commands;
    bool _containsTimestamp{};
    bool _terrain{};
    bool _claimed{};
};

class TiledRasterPlan final {
public:
    static TiledRasterPlan* Decode(radray::FrameSlot& slot, std::pmr::memory_resource& memory,
                                   std::span<const radray::byte> record, luciora_gpu_renderer* owner, uint32_t maxColors,
                                   bool supportsMemorylessAttachments, std::string_view name, bool managed);
    static TiledRasterPlan* Create(radray::FrameSlot& slot, std::pmr::memory_resource& memory, luciora_gpu_renderer* owner, radray::Rect area,
                                   const radray::shared_ptr<const radray::gpu::TiledPassLayout>& layout,
                                   std::span<const RasterPassPlan::Target> attachments, std::string_view name);
    void Replay(radray::RDGBuilder& graph, FrameTextureImports& imports, const FrameTimestamps& timestamps,
                radray::RDGBufferHandle instanceBuffer);
    bool WritesColor(const luciora_gpu_texture* texture) const noexcept;
    bool WritesAnyTextureOf(const ImmediateDraw& draw) const noexcept;
    std::span<RasterPassPlan*> Stages;

private:
    std::string_view _name;
    std::span<RasterPassPlan::Attachment> _attachments;
};
}  // namespace luciora
