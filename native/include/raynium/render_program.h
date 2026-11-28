#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include <radray/gpu/types.h>
#include <radray/shader/shader_layout.h>
#include <radray/types.h>
#include <raynium/frame_upload.h>
#include <raynium/resource_uploads.h>
#include <raynium/shader_pack.h>

namespace raynium {
struct RasterPipelineState {
    radray::vector<radray::gpu::VertexBufferLayout> Vertices;
    radray::vector<radray::gpu::VertexAttribute> Attributes;
    radray::gpu::PrimitiveState Primitive = radray::gpu::PrimitiveState::Default();
    std::optional<radray::gpu::DepthStencilState> Depth;
    radray::vector<radray::gpu::ColorTargetState> Colors;
};

class RasterProgram final {
public:
    radray::vector<radray::byte> ExternalBytes;
    uint32_t PushId{};
    uint32_t PushBytes{};
    radray::unique_ptr<ShaderProgram> Program;
    radray::unique_ptr<radray::gpu::Shader> Vs;
    radray::unique_ptr<radray::gpu::Shader> Ps;
    radray::array<radray::shared_ptr<radray::gpu::BindingGroupLayout>, kRasterBindingGroups> Groups;
    radray::shared_ptr<radray::gpu::BindingGroupLayout> DrawBasesLayout;
    uint32_t DrawBasesGroup{2};
    uint32_t DrawBasesSlot{};
    radray::unique_ptr<radray::gpu::PipelineLayout> Layout;
    radray::array<radray::vector<uint32_t>, kRasterBindingGroups> Required;
    radray::vector<uint32_t> Samplers;
    radray::array<uint64_t, kRasterBindingGroups> RequiredMask{};
    uint64_t SamplerMask{};
    bool HasHighBindings{};
    std::optional<radray::shader::ShaderBindingReference> ResidentFrame;
    std::optional<radray::shader::ShaderBindingReference> OriginalQuads;
    bool ReflectedGroups{};
    std::optional<uint32_t> PerViewSlot;
    bool BindWorldView(FrameParameterBindings& bindings, radray::RDGPrepareContext& ctx, radray::RDGBufferHandle handle) const;

    bool BindTexture(FrameParameterBindings& groups, radray::RDGPrepareContext& ctx, const rn_texture& texture, radray::RDGTextureHandle handle,
                     uint16_t slot, uint32_t routing, uint8_t flags, const rn_texture_sampling& sampling) const;

    bool RequiresBinding(uint32_t group, uint32_t slot) const noexcept;
    bool HasSampler(uint32_t slot) const noexcept;
};

}  // namespace raynium
