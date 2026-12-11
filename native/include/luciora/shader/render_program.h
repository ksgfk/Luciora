#pragma once
#include <luciora/shader/srp_shader_library.h>

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include <radray/gpu/types.h>
#include <radray/shader/shader_layout.h>
#include <radray/types.h>
#include <luciora/graph/frame_upload.h>
#include <luciora/graph/resource_uploads.h>

namespace luciora {
struct RasterPipelineState {
    bool Points{};
    radray::vector<radray::gpu::VertexBufferLayout> Vertices;
    radray::gpu::PrimitiveState Primitive = radray::gpu::PrimitiveState::Default();
    std::optional<radray::gpu::DepthStencilState> Depth;
    radray::vector<radray::gpu::ColorTargetState> Colors;
};

class RasterProgram final {
public:
    uint32_t PushId{};
    uint32_t PushBytes{};
    std::optional<uint32_t> PointParams, PointIndices;
    radray::array<std::optional<uint32_t>, 16> PointVertices{};
    radray::array<radray::shared_ptr<radray::gpu::BindingGroupLayout>, kRasterBindingGroups> Groups;
    radray::shared_ptr<radray::gpu::BindingGroupLayout> DrawBasesLayout;
    uint32_t DrawBasesGroup{2};
    uint32_t DrawBasesSlot{};
    radray::array<radray::vector<uint32_t>, kRasterBindingGroups> Required;
    radray::array<uint64_t, kRasterBindingGroups> RequiredMask{};
    radray::InlineVector<radray::shader::ShaderBindingReference, 4> DiffuseTextures;
    bool HasHighBindings{};
    std::optional<radray::shader::ShaderBindingReference> ResidentFrame;
    std::optional<radray::shader::ShaderBindingReference> OriginalQuads, PackedTerrain;
    std::optional<uint32_t> PerViewSlot;
    bool BindWorldView(FrameParameterBindings& bindings, radray::RDGPrepareContext& ctx, radray::RDGBufferHandle handle) const;

    bool BindTexture(FrameParameterBindings& groups, radray::RDGPrepareContext& ctx, const lc_texture& texture, radray::RDGTextureHandle handle,
                     uint16_t slot, uint32_t routing, uint8_t flags, const lc_texture_sampling& sampling) const;

    bool RequiresBinding(uint32_t group, uint32_t slot) const noexcept;
};

}  // namespace luciora
