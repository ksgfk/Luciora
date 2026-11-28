#include <raynium/render_program.h>

#include <algorithm>
#include <utility>

#include <radray/logger.h>

namespace raynium {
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

bool RasterProgram::HasSampler(uint32_t slot) const noexcept {
    if (slot < 64u) return (SamplerMask & (uint64_t{1} << slot)) != 0;
    if (!HasHighBindings) return false;
    return std::find(Samplers.begin(), Samplers.end(), slot) != Samplers.end();
}

bool RasterProgram::BindTexture(FrameParameterBindings& groups, radray::RDGPrepareContext& ctx, const rn_texture& texture, radray::RDGTextureHandle handle,
                                uint16_t slot, uint32_t routing, uint8_t flags, const rn_texture_sampling& sampling) const {
    const uint32_t group = ReflectedGroups ? routing & 0xffffu : 1;
    if (group >= Groups.size()) return false;
    if (RequiresBinding(group, slot)) {
        auto* view = GetSamplingView(ctx, texture, handle, sampling);
        if (!view) return false;
        groups.Group(group).push_back({slot, 0, view});
    }
    const uint32_t sampler = ReflectedGroups ? (routing >> 16) - 1u : slot + 1u;
    if (ReflectedGroups ? sampler != UINT32_MAX && RequiresBinding(group, sampler) : HasSampler(sampler)) {
        auto* state = GetTextureSampler(ctx.GetSlot().GetDevice(), flags, sampling);
        if (!state) return false;
        groups.Group(group).push_back({sampler, 0, state});
    }
    return true;
}

}  // namespace raynium
