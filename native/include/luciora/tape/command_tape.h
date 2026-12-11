#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory_resource>
#include <optional>
#include <span>
#include <type_traits>

#include <radray/memory.h>
#include <radray/runtime/rdg.h>
#include <luciora/bridge.h>
#include <luciora/tape/output_pass.h>
#include <luciora/pipeline/data_driven_blit_pass.h>
#include <luciora/graph/frame_readbacks.h>
#include <luciora/pipeline/immediate_pass.h>
#include <luciora/graph/resource_uploads.h>
#include <luciora/graph/timestamp_queries.h>
#include <luciora/pipeline/world_renderer.h>

namespace luciora {
class OutputPassResources;
class SrpShaderLibrary;

class FrameTapePlan {
public:
    radray::gpu::SwapChainFormat OutputFormat{radray::gpu::SwapChainFormat::BT709_G22_8BIT};
    HdrPresentationParams Presentation{};
    void Measure(lc_frame_metrics& metrics) const;
    bool Replay(
        radray::RDGBuilder& graph,
        FrameTextureImports& imports,
        SrpShaderLibrary& shaders,
        const FrameTimestamps& timestamps,
        const FrameReadbacks& readbacks,
        radray::RDGTextureHandle backBuffer, WorldRenderer* renderer = nullptr);

protected:
    struct Region {
        const lc_texture* Texture{};
        radray::gpu::TextureRegion2D Area{};
        bool Full{};
    };

    struct Clear {
        Region Target;
        radray::gpu::ColorClearValue Value{};
        bool Stencil{};
    };

    struct Upload {
        Region Target;
        std::span<const radray::byte> Pixels;
        uint32_t Pitch{};
    };

    struct WriteBuffer {
        lc_buffer* Target{};
        uint64_t Offset{};
        std::span<const radray::byte> Borrowed;
    };

    struct CopyBuffer {
        lc_buffer* Source{};
        lc_buffer* Destination{};
        uint64_t SrcOffset{};
        uint64_t DstOffset{};
        uint64_t Size{};
        uint64_t StagingOffset{};
    };

    struct TextureBuffer {
        Region Image;
        lc_buffer* Buffer{};
        uint64_t Offset{};
        uint64_t Pitch{};
        uint64_t StagingOffset{};
        uint32_t AlignedPitch{};
        bool ToImage{};
        bool Direct{};
    };

    struct Timestamp {
        uint32_t PhysicalIndex{};
    };

    struct CompositeUi {
        lc_texture* Mirror;
        lc_texture* Ui;
    };

    struct Blit {
        Region Source;
    };

    struct Copy {
        Region Source;
        Region Destination;
    };

    using TapeOp = FrameOp<Clear, Upload, Copy, Blit, Timestamp, WriteBuffer, CopyBuffer, TextureBuffer, RasterPassPlan, TiledRasterPlan,
                           DataDrivenBlitPass, CompiledWorldInput, CompositeUi>;
    static void MeasureCommands(std::span<const TapeOp> commands, lc_frame_metrics& metrics);

    void ReplayTextureBuffer(
        radray::RDGBuilder& graph,
        FrameTextureImports& imports,
        const FrameReadbacks& readbacks,
        const TextureBuffer& op);

    std::span<TerrainView> _views;
    std::span<GeometryUpload> _worldUploads;
    std::span<const radray::byte> _instanceUploads;
    std::span<radray::gpu::DrawIndexedIndirectArguments> _geometryIndirectArgs;
    std::span<TapeOp> _commands;
};
static_assert(std::is_trivially_destructible_v<FrameTapePlan> && std::is_trivially_destructible_v<RasterPassPlan>);

class TapeCompiler final : public FrameTapePlan {
public:
    explicit TapeCompiler(radray::FrameSlot& slot);
    ~TapeCompiler() noexcept;
    TapeCompiler(const TapeCompiler&) = delete;
    TapeCompiler& operator=(const TapeCompiler&) = delete;
    void Reset();
    bool PrepareViews(
        const lc_batch_desc& batch,
        TerrainResidency& terrain,
        const MeshPassResources& mesh,
        bool indirect);
    bool Compile(
        const lc_batch_desc& batch,
        lc_renderer* owner,
        const SrpShaderLibrary& shaders,
        const StaticGeometryRegistry& staticGeometry,
        const TerrainResidency& terrain,
        FrameReadbacks& frame,
        FrameTimestamps& timestamps);
    bool HasBlit() const noexcept;
    bool HasOffscreenCommands() const noexcept;
    void FinishUploads(std::pmr::vector<GeometryUpload>& uploads);

private:
    class CountingUpstream final : public std::pmr::memory_resource {
    public:
        explicit CountingUpstream(std::pmr::memory_resource& upstream) noexcept;
        uint64_t Calls{};
        uint64_t Bytes{};

    private:
        void* do_allocate(size_t bytes, size_t alignment) override;
        void do_deallocate(void* data, size_t bytes, size_t alignment) override;
        bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override;
        std::pmr::memory_resource& _upstream;
    };

    radray::FrameSlot& _slot;
    bool _hasBlit{};
    bool _hasOffscreenCommands{};
    radray::HeapMemoryResource _recordsHeap;
    CountingUpstream _recordsUpstream;
    size_t _recordsCapacity{128 * 1024};
    void* _recordsBuffer{};
    std::optional<std::pmr::monotonic_buffer_resource> _records;
    radray::vector<TerrainView> _viewStorage;
    radray::vector<GeometryUpload> _uploads;
};
}  // namespace luciora
