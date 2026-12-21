#pragma once

#include <optional>
#include <span>
#include <string_view>

#include <radray/shader/shader_layout.h>

namespace luciora {
struct SrpColorState {
    bool OverrideBlend{};
    std::optional<radray::gpu::BlendState> Blend;
    std::optional<radray::gpu::ColorWrites> WriteMask;
};

// Missing fields inherit the calling RenderPipeline. Independent kernels supply fresh defaults.
class SrpPassStateTemplate final {
public:
    static std::optional<SrpPassStateTemplate> Parse(std::string_view text, const radray::shader::ShaderFamilyLayoutDesc& family);
    bool Apply(radray::gpu::PrimitiveState& primitive, std::optional<radray::gpu::DepthStencilState>& depth,
               std::span<radray::gpu::ColorTargetState> colors) const;
    bool HasAttachments() const noexcept;
    bool Accepts(size_t count) const noexcept;
    radray::vector<radray::shader::ShaderBindingReference> SrgbTextures;

private:
    std::optional<radray::gpu::CullMode> _cull;
    std::optional<radray::gpu::PolygonMode> _polygon;
    std::optional<radray::gpu::CompareFunction> _test;
    std::optional<bool> _write;
    SrpColorState _color;
    std::optional<radray::vector<SrpColorState>> _attachments;
};
}  // namespace luciora
