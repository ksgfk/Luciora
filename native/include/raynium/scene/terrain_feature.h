#pragma once

#include <cstdint>
#include <memory_resource>
#include <span>

#include <radray/gpu/types.h>
#include <radray/runtime/mesh_draw_command.h>
#include <radray/runtime/rdg.h>
#include <radray/types.h>
#include <raynium/graph/frame_upload.h>
#include <raynium/scene/terrain_residency.h>

namespace raynium {
struct RasterPassTargets;
class ImmediatePipeline;
bool SubmitPreparedTerrainDirectDraws(
    radray::gpu::GraphicsCommandEncoder& encoder,
    std::span<const radray::VisibleMeshDrawCommand> reps,
    const radray::PreparedMeshPassIndirectDraws& draws,
    const radray::MeshPassSubmitArgs& bindings) noexcept;

class TerrainView final {
public:
    radray::RDGBufferHandle Constants(radray::RDGBuilder& graph, uint32_t width, uint32_t height);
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
    const radray::VertexBufferPool* VertexPool{};
    const radray::VertexBufferPool* TranslucentVertexPool{};
    const radray::IndexBufferPool* NarrowIndexPool{};
    const radray::VertexBufferPool* CompactVertexPool{};
    const radray::IndexBufferPool* QuadIndexPool{};
    const radray::IndexBufferPool* TranslucentIndexPool{};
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
        const rn_texture* Image{};
        rn_texture_sampling Sampling{};
        uint32_t Flags{};
        radray::RDGTextureHandle Handle;
    };

    bool Decode(std::pmr::memory_resource& memory, const rn_world_terrain& terrain, uint32_t stage,
                std::span<const rn_world_target> inputs, std::span<TerrainView> views, rn_renderer* owner,
                const RasterPassTargets& targets, const radray::Rect& area, ImmediatePipeline* selected = nullptr);
    void Import(radray::RDGBuilder& graph, FrameTextureImports& imports);
    void Declare(radray::RDGRasterPassBuilder& pass) const;
    bool Prepare(radray::RDGPrepareContext& ctx, radray::gpu::TextureFormat depth);
    bool Record(radray::gpu::GraphicsCommandEncoder& enc) const;

    TerrainView* View{};
    ShaderResourceBindings* Compat{};
    std::span<const radray::VisibleMeshDrawCommand> Reps;
    uint32_t Stage{};
    radray::Rect Scissor{};
    radray::array<const rn_texture*, 3> Sources{};
    radray::array<uint32_t, 3> Mips{};
    radray::array<radray::RDGTextureHandle, 3> Reads;
    radray::RDGBufferHandle FrameConstants;
    radray::RDGBufferHandle InstanceInput, QuadInput;
    radray::array<MaterialBinding, 2> Materials;
    radray::RDGBufferSlice InstanceSlice{};
    radray::RDGBufferSlice IndirectSlice{};
    radray::array<radray::gpu::ShaderParameterSet*, 3> ParameterSets{};
    bool Active{};

private:
    std::pmr::memory_resource* _planMemory{};
};
}  // namespace raynium
