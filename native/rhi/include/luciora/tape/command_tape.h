#pragma once
#include <luciora/world/visible_scene.h>

#include <luciora/graph/frame_plan.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory_resource>
#include <optional>
#include <span>
#include <type_traits>

#include <radray/memory.h>
#include <radray/runtime/rdg.h>
#include <luciora/gpu.h>
#include <luciora/tape/output_pass.h>
#include <luciora/pipeline/data_driven_blit_pass.h>
#include <luciora/graph/frame_readbacks.h>
#include <luciora/pipeline/immediate_pass.h>
#include <luciora/graph/resource_uploads.h>
#include <luciora/graph/timestamp_queries.h>

namespace luciora {
class OutputPassResources;
class RhiPipelineLibrary;

class FrameTapePlan {
public:
    radray::gpu::SwapChainFormat OutputFormat{radray::gpu::SwapChainFormat::BT709_G22_8BIT};
    HdrPresentationParams Presentation{};
    void Measure(luciora_gpu_frame_metrics& metrics) const;
    bool Replay(
        radray::RDGBuilder& graph,
        FrameTextureImports& imports,
        RhiPipelineLibrary& shaders,
        const FrameTimestamps& timestamps,
        const FrameReadbacks& readbacks,
        radray::RDGTextureHandle backBuffer,
        radray::IntrusivePtr<radray::GpuBuffer>& terrainIndices);

protected:
    struct Region {
        const luciora_gpu_texture* Texture{};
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
        luciora_gpu_buffer* Target{};
        uint64_t Offset{};
        std::span<const radray::byte> Borrowed;
    };

    struct CopyBuffer {
        luciora_gpu_buffer* Source{};
        luciora_gpu_buffer* Destination{};
        uint64_t SrcOffset{};
        uint64_t DstOffset{};
        uint64_t Size{};
        uint64_t StagingOffset{};
    };

    struct TextureBuffer {
        Region Image;
        luciora_gpu_buffer* Buffer{};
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

    struct Canvas {
        luciora_gpu_texture* Mirror;
        luciora_gpu_texture* Depth;
        RasterPassPlan::LocalColor* Colors;
        bool Resolve;
    };
    struct CompositeUi {
        luciora_gpu_texture* Mirror;
        luciora_gpu_texture* Ui;
    };

    struct Blit {
        Region Source;
    };

    struct Copy {
        Region Source;
        Region Destination;
    };

    using TapeOp = FrameOp<Clear, Upload, Copy, Blit, Timestamp, WriteBuffer, CopyBuffer, TextureBuffer, RasterPassPlan, TiledRasterPlan,
                           DataDrivenBlitPass, CompositeUi, Canvas>;
    static void MeasureCommands(std::span<const TapeOp> commands, luciora_gpu_frame_metrics& metrics);

    void ReplayTextureBuffer(
        radray::RDGBuilder& graph,
        FrameTextureImports& imports,
        const FrameReadbacks& readbacks,
        const TextureBuffer& op);

    WorldRenderer* _world{};
    uint64_t _terrainIndexUpload{};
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
    bool Compile(
        const luciora_gpu_batch_desc& batch,
        luciora_gpu_renderer* owner,
        RhiPipelineLibrary& shaders,
        const StaticGeometryRegistry& staticGeometry,
        VisibleScene& terrain,
        FrameReadbacks& frame,
        FrameTimestamps& timestamps);
    bool HasBlit() const noexcept;
    bool HasOffscreenCommands() const noexcept;
    void FinishUploads(std::pmr::vector<GeometryUpload>& uploads);

private:
    radray::FrameSlot& _slot;
    bool _hasBlit{};
    bool _hasOffscreenCommands{};
    radray::HeapMemoryResource _recordsHeap;
    CountingUpstream _recordsUpstream;
    size_t _recordsCapacity{128 * 1024};
    void* _recordsBuffer{};
    std::optional<std::pmr::monotonic_buffer_resource> _records;
    radray::vector<GeometryUpload> _uploads;
};
}  // namespace luciora
