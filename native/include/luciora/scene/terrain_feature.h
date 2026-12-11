#pragma once

#include <cstdint>
#include <memory_resource>
#include <span>
#include <type_traits>

#include <radray/gpu/types.h>
#include <radray/runtime/rdg.h>
#include <radray/types.h>
#include <luciora/graph/frame_upload.h>
#include <luciora/scene/terrain_residency.h>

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
    std::span<const radray::byte> Push;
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
    radray::RDGBufferHandle Constants(radray::RDGBuilder& graph, uint32_t width, uint32_t height, bool linearWorld);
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
    bool LinearConstants{};
};

class ShaderResourceBindings;

class TerrainFeature final {
public:
    struct MaterialBinding {
        const lc_texture* Image{};
        lc_texture_sampling Sampling{};
        uint32_t Flags{};
        radray::RDGTextureHandle Handle;
    };

    bool Decode(std::pmr::memory_resource& memory, const lc_world_terrain& terrain, uint32_t stage,
                std::span<const lc_world_target> inputs, std::span<TerrainView> views, lc_renderer* owner,
                const RasterPassTargets& targets, const radray::Rect& area, ImmediatePipeline* selected = nullptr);
    void Import(radray::RDGBuilder& graph, FrameTextureImports& imports);
    void Declare(radray::RDGRasterPassBuilder& pass) const;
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
    radray::array<const lc_texture*, 3> Sources{};
    radray::array<uint32_t, 3> Mips{};
    radray::array<radray::RDGTextureHandle, 3> Reads;
    radray::RDGBufferHandle FrameConstants;
    radray::RDGBufferHandle InstanceInput, QuadInput;
    radray::array<MaterialBinding, 2> Materials;
    radray::RDGBufferSlice InstanceSlice{};
    radray::RDGBufferSlice IndirectSlice{};
    radray::array<radray::gpu::ShaderParameterSet*, 3> ParameterSets{};
    bool Active{};
    bool LinearWorld{};

private:
    std::span<const radray::gpu::TextureFormat> _colors;
    std::pmr::memory_resource* _planMemory{};
};
static_assert(std::is_trivially_destructible_v<TerrainFeature>);
}  // namespace luciora
