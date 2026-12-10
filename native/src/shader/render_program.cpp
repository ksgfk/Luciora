#include <luciora/shader/render_program.h>

#include <algorithm>
#include <utility>

#include <radray/logger.h>

namespace luciora {
bool RasterProgram::RequiresBinding(uint32_t group, uint32_t slot) const noexcept {
    if (slot < 64u) return (RequiredMask[group] & (uint64_t{1} << slot)) != 0;
    if (!HasHighBindings) return false;
    const auto& used = Required[group];
    return std::find(used.begin(), used.end(), slot) != used.end();
}

bool RasterProgram::BindWorldView(FrameParameterBindings& bindings, radray::RDGPrepareContext& ctx, radray::RDGBufferHandle handle) const {
    if (!PerViewSlot) return true;
    auto& group = bindings.Group(0);
    if (std::ranges::find(group, *PerViewSlot, &radray::TransientParameterBinding::BindingId) != group.end()) return true;
    if (!handle.IsValid()) return false;
    group.push_back(FrameConstantBinding(*PerViewSlot, ctx.ResolveBuffer(handle)));
    return true;
}

bool RasterProgram::BindTexture(FrameParameterBindings& groups, radray::RDGPrepareContext& ctx, const lc_texture& texture, radray::RDGTextureHandle handle,
                                uint16_t slot, uint32_t routing, uint8_t flags, const lc_texture_sampling& sampling) const {
    const uint32_t group = routing & 0xffffu;
    if (group >= Groups.size()) return false;
    if (RequiresBinding(group, slot)) {
        const unsigned dimension = flags >> 6;
        const bool cube = (texture.Flags & LC_TEXTURE_CUBE) != 0;
        if (dimension && ((dimension >= 2) != cube || (dimension == 2 && texture.Desc.ArrayLayers != 6))) {
            RADRAY_ERR_LOG("Sampling view dimension is incompatible with the texture");
            return false;
        }
        const bool diffuse = std::ranges::find(DiffuseTextures, radray::shader::ShaderBindingReference{group, slot}) != DiffuseTextures.end();
        auto* view = GetSamplingView(ctx, texture, handle, sampling, (dimension & 1u) != 0, diffuse);
        if (!view) return false;
        groups.Group(group).push_back({slot, 0, view});
    }
    const uint32_t sampler = (routing >> 16) - 1u;
    if (sampler != UINT32_MAX && RequiresBinding(group, sampler)) {
        auto* state = GetTextureSampler(ctx.GetSlot().GetDevice(), flags & 63u, sampling);
        if (!state) return false;
        groups.Group(group).push_back({sampler, 0, state});
    }
    return true;
}

}  // namespace luciora
