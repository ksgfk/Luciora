#pragma once

#include <cstdint>
#include <memory_resource>
#include <span>
#include <type_traits>

#include <radray/gpu/types.h>
#include <radray/runtime/rdg.h>
#include <radray/types.h>
#include <luciora/graph/frame_upload.h>
#include <luciora/graph/world_view_globals.h>
#include <luciora/geometry/terrain_residency.h>

namespace luciora {
struct RasterPassTargets;
class ImmediatePipeline;

struct TerrainSubmitParams {
    radray::gpu::GraphicsPipelineState* RegularPipeline{};
    radray::gpu::GraphicsPipelineState* CompactPipeline{};
    std::span<radray::gpu::ShaderParameterSet* const> ParameterSets{};
    radray::RDGBufferSlice InstanceSlice{};
    radray::RDGBufferSlice IndirectSlice{};
    std::span<radray::gpu::ShaderParameterSet* const> PackedSets{};
    uint32_t PackedGroup{};
    std::span<const radray::byte> Push{};
    uint32_t PushId{};
    bool UseIndirect{};
    bool SupportsIndirectFirstInstance{};
    uint32_t MaxDrawIndirectCount{1};
};

bool SubmitTerrainDrawBatches(
    radray::gpu::GraphicsCommandEncoder& encoder,
    std::span<const TerrainDrawBatch> batches,
    std::span<const radray::gpu::DrawIndexedIndirectArguments> arguments,
    const TerrainSubmitParams& params) noexcept;

class TerrainView final {
public:
    radray::RDGBufferHandle Parameters(radray::RDGBuilder& graph, uint32_t width, uint32_t height);
    void Import(radray::RDGBuilder& graph);

    TerrainViewDrawData* Draws{};
    TerrainFrame Frame;
    radray::vector<GeometryUpload> Uploads;
    radray::RDGBufferHandle ConstantsBuffer;
    radray::RDGBufferHandle Instances;
    radray::array<radray::RDGBufferHandle, 3> LogicalInstances;
    radray::array<radray::RDGBufferHandle, 3> OriginalQuads;
    radray::array<radray::RDGBufferHandle, 3> IndirectByLayer;
    const MeshPassResources* Mesh{};
    const radray::gpu::GpuDeviceCapabilities* Capabilities{};
    bool UseIndirect{};
    uint32_t IndirectLimit{};
    uint32_t AtlasWidth{};
    uint32_t AtlasHeight{};
};

class ShaderResourceBindings;

class TerrainFeature final {
public:
    struct MaterialBinding {
        const luciora_gpu_texture* Image{};
        luciora_gpu_texture_sampling Sampling{};
        uint32_t Flags{};
        radray::RDGTextureHandle Handle;
    };

    bool Decode(std::pmr::memory_resource& memory, const luciora_gpu_world_terrain& terrain, uint32_t stage,
                std::span<TerrainView> views, luciora_gpu_renderer* owner,
                const RasterPassTargets& targets, const radray::Rect& area, ImmediatePipeline* selected = nullptr);
    void Import(radray::RDGBuilder& graph, FrameTextureImports& imports);
    template <class Builder>
    void Declare(Builder& pass) const;
    bool Prepare(radray::RDGPrepareContext& ctx, radray::gpu::TextureFormat depth);
    bool Record(radray::gpu::GraphicsCommandEncoder& enc) const;

    TerrainView* View{};
    ShaderResourceBindings* Compat{};
    std::span<radray::RDGBufferHandle> VertexReads;
    std::span<radray::RDGBufferHandle> IndexReads;
    std::span<radray::RDGBufferHandle> PackedReads;
    std::span<radray::gpu::ShaderParameterSet*> PackedSets;
    radray::gpu::GraphicsPipelineState* RegularPipeline{};
    radray::gpu::GraphicsPipelineState* CompactPipeline{};
    uint32_t Stage{};
    radray::Rect Scissor{};
    const radray::gpu::TiledStageTarget* Tiled{};
    radray::RDGBufferHandle TerrainConstants;
    WorldViewInputs WorldView;
    uint32_t RenderWidth{}, RenderHeight{};
    radray::RDGBufferHandle InstanceInput, QuadInput, IndirectInput;
    radray::array<MaterialBinding, 2> Materials;
    radray::RDGBufferSlice InstanceSlice{};
    radray::RDGBufferSlice IndirectSlice{};
    radray::array<radray::gpu::ShaderParameterSet*, 3> ParameterSets{};
    bool Active{};

private:
    std::span<const radray::gpu::TextureFormat> _colors;
    std::pmr::memory_resource* _planMemory{};
};
static_assert(std::is_trivially_destructible_v<TerrainFeature>);
}  // namespace luciora
