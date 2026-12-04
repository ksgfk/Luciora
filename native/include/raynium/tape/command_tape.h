#pragma once

#include <cstdint>
#include <functional>
#include <memory_resource>
#include <span>
#include <type_traits>

#include <radray/runtime/rdg.h>
#include <radray/runtime/readback_queue.h>
#include <raynium/bridge.h>
#include <raynium/pipeline/data_driven_blit_pass.h>
#include <raynium/session/frame_readbacks.h>
#include <raynium/tape/immediate_pass.h>
#include <raynium/session/resource_uploads.h>
#include <raynium/session/timestamp_queries.h>
#include <raynium/pipeline/scriptable_renderer.h>

namespace raynium {
class OutputPassResources;
class SrpShaderLibrary;

class FrameTapePlan {
public:
    void Measure(rn_frame_metrics& metrics) const;
    void Replay(
        radray::RDGBuilder& graph,
        FrameTextureImports& imports,
        radray::AsyncReadbackQueue& queue,
        SrpShaderLibrary& shaders,
        const FrameTimestamps& timestamps,
        const FrameReadbacks& readbacks,
        radray::RDGTextureHandle backBuffer);

protected:
    struct Region {
        const rn_texture* Texture{};
        radray::gpu::TextureRegion2D Area{};
        bool Full{};
    };

    struct Clear {
        Region Target;
        radray::gpu::ColorClearValue Value{};
    };

    struct Capture {
        Region Source;
        uint64_t Id{};
    };

    struct Upload {
        Region Target;
        std::span<const radray::byte> Pixels;
        uint32_t Pitch{};
    };

    struct WriteBuffer {
        rn_buffer* Target{};
        uint64_t Offset{};
        std::span<const radray::byte> Borrowed;
    };

    struct CopyBuffer {
        rn_buffer* Source{};
        rn_buffer* Destination{};
        uint64_t SrcOffset{};
        uint64_t DstOffset{};
        uint64_t Size{};
        uint64_t StagingOffset{};
    };

    struct TextureBuffer {
        Region Image;
        rn_buffer* Buffer{};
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

    struct Blit {
        Region Source;
    };

    struct Copy {
        Region Source;
        Region Destination;
    };

    using TapeOp = FrameOp<Clear, Capture, Upload, Copy, Blit, Timestamp, WriteBuffer, CopyBuffer, TextureBuffer, RasterPassPlan,
                           DataDrivenBlitPass, WorldRenderPlan>;
    static void MeasureCommands(std::span<const TapeOp> commands, rn_frame_metrics& metrics);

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
    TapeCompiler(radray::FrameSlot& slot, std::pmr::memory_resource& framePlans);
    bool PrepareViews(
        const rn_batch_desc& batch,
        TerrainResidency& terrain,
        const MeshPassResources& mesh,
        bool indirect);
    bool Compile(
        const rn_batch_desc& batch,
        rn_renderer* owner,
        const SrpShaderLibrary& shaders,
        const ScriptableRenderer& worldRenderer,
        const StaticGeometryRegistry& staticGeometry,
        const TerrainResidency& terrain,
        FrameReadbacks& frame,
        const std::function<bool(uint64_t, uint32_t, uint32_t)>& reserveCapture,
        FrameTimestamps& timestamps);
    bool HasBlit() const noexcept { return _hasBlit; }
    bool HasOffscreenCommands() const noexcept { return _hasOffscreenCommands; }
    void FinishUploads(std::pmr::vector<GeometryUpload>& uploads);

private:
    radray::FrameSlot& _slot;
    bool _hasBlit{};
    bool _hasOffscreenCommands{};
    std::pmr::monotonic_buffer_resource _records;
    std::pmr::vector<TerrainView> _viewStorage;
    radray::vector<GeometryUpload> _uploads;
};
}  // namespace raynium
