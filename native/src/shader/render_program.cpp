#include <luciora/shader/render_program.h>

#include <algorithm>
#include <cstring>
#include <luciora/graph/frame_plan.h>
#include <utility>

#include <radray/logger.h>

namespace luciora {
// IDs are compact within each family. Match the captured family to its world pass once by reflected name.
bool RasterProgram::MapWorldBindings(const radray::ShaderAsset& source, const radray::ShaderAsset& target,
                                     const radray::shader::ShaderVariantTargetInterfaceDesc& iface) {
    auto& remap = _worldSlots.emplace();
    for (const auto& group : source.GetLayoutDesc().Groups) {
        if (group.GroupSlot >= remap.size()) return false;
        auto& slots = remap[group.GroupSlot];
        for (const auto& entry : group.Bindings) {
            const auto loc = target.FindBinding(entry.Name);
            if (!loc || std::ranges::find(iface.ActiveBindings, loc->Reference) == iface.ActiveBindings.end()) continue;
            const auto from = entry.Binding.BindingId;
            if (loc->Reference.GroupSlot != group.GroupSlot || loc->Reference.BindingId >= UINT16_MAX || from >= UINT16_MAX ||
                entry.Binding.Kind != loc->Kind) return false;
            if (slots.size() <= from) slots.resize(from + 1, UINT16_MAX);
            slots[from] = uint16_t(loc->Reference.BindingId);
        }
    }
    return true;
}

std::span<const radray::byte> RasterProgram::RouteWorldBindings(std::pmr::memory_resource& memory, std::span<const radray::byte> bindings) const {
    if (!_worldSlots || bindings.empty()) return bindings;
    auto routed = FrameArray<lc_world_binding>(memory, bindings.size() / sizeof(lc_world_binding));
    size_t used = 0;
    for (size_t i = 0; i < routed.size(); ++i) {
        lc_world_binding b;
        std::memcpy(&b, bindings.data() + i * sizeof(b), sizeof(b));
        if (b.kind >= 3) {
            const auto group = b.routing & 0xffffu;
            if (group >= _worldSlots->size()) continue;
            const auto& slots = (*_worldSlots)[group];
            const auto map = [&](uint32_t slot) -> uint16_t { return slot < slots.size() ? slots[slot] : UINT16_MAX; };
            b.slot = map(b.slot);
            const auto sampler = map((b.routing >> 16) - 1u);
            if (b.slot == UINT16_MAX && sampler == UINT16_MAX) continue;
            b.routing = group | (sampler == UINT16_MAX ? 0u : (uint32_t(sampler) + 1u) << 16);
        }
        routed[used++] = b;
    }
    return std::as_bytes(routed.first(used));
}

bool RasterProgram::RequiresBinding(uint32_t group, uint32_t slot) const noexcept {
    if (slot < 64u) return (RequiredMask[group] & (uint64_t{1} << slot)) != 0;
    if (!HasHighBindings) return false;
    const auto& used = Required[group];
    return std::find(used.begin(), used.end(), slot) != used.end();
}

bool RasterProgram::BindWorldView(FrameParameterBindings& bindings, radray::RDGPrepareContext& ctx, radray::RDGBufferHandle handle) const {
    return Globals.Bind(bindings, ctx, handle);
}

bool RasterProgram::BindPixelLocal(FrameParameterBindings& groups, radray::RDGPrepareContext& ctx, uint16_t slot, uint32_t routing, uint32_t input) const {
    const uint32_t group = routing & 0xffffu;
    if (group >= Groups.size()) return false;
    if (!RequiresBinding(group, slot)) return true;
    auto view = ctx.ResolvePixelLocal(input);
    if (!view) return false;
    groups.Group(group).push_back({slot, 0, view.Get()});
    return true;
}

bool RasterProgram::BindWaterMask(FrameParameterBindings& groups, radray::RDGPrepareContext& ctx, radray::RDGTextureHandle handle,
                                  uint16_t slot, uint32_t routing, uint8_t flags, const lc_texture_sampling& sampling) const {
    const uint32_t group = routing & 0xffffu;
    if (group >= Groups.size()) return false;
    if (RequiresBinding(group, slot)) {
        if (!handle.IsValid()) return false;
        auto view = ctx.ResolveView(handle, radray::gpu::TextureViewUsage::Resource);
        if (!view) return false;
        groups.Group(group).push_back({slot, 0, view.Get()});
    }
    const uint32_t sampler = (routing >> 16) - 1u;
    if (sampler != UINT32_MAX && RequiresBinding(group, sampler)) {
        auto* state = GetTextureSampler(ctx.GetSlot().GetDevice(), flags & 63u, sampling);
        if (!state) return false;
        groups.Group(group).push_back({sampler, 0, state});
    }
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
