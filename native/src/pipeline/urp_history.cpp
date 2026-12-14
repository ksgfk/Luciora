#include <luciora/pipeline/urp_history.h>

#include <luciora/pipeline/world_renderer.h>

namespace luciora {
std::optional<UrpHistory> UrpHistory::Create(radray::gpu::Device& device, uint32_t width, uint32_t height, uint32_t depth) {
    using radray::gpu::TextureDimension;
    using radray::gpu::TextureUse;
    const radray::GpuTextureDescriptor desc{.Dim = depth == 1 ? TextureDimension::Dim2D : TextureDimension::Dim3D,
                                            .Width = width,
                                            .Height = height,
                                            .ArrayLayers = depth,
                                            .Format = radray::gpu::TextureFormat::RGBA16_FLOAT,
                                            .Usage = (depth == 1 ? TextureUse::RenderTarget : TextureUse::UnorderedAccess) | TextureUse::Resource};
    UrpHistory result{};
    for (auto& image : result.Images) {
        image = radray::GpuTexture::Create(device, desc).Release();
        if (!image) return {};
    }
    return result;
}

bool UrpHistory::Ensure(std::optional<UrpHistory>& history, WorldDraws& draws, uint32_t width, uint32_t height, uint32_t depth) {
    if (history) {
        const auto& desc = history->Images[0]->GetDesc();
        if (desc.Width == width && desc.Height == height && desc.ArrayLayers == depth) return true;
    }
    history = Create(draws.Imports.Slot().GetDevice(), width, height, depth);
    return history.has_value();
}

TemporalReprojection UrpViewHistory::Reproject(const WorldDraws& draws) const {
    auto settings = TemporalReprojection::Between(*draws.Shared.View, View);
    if (draws.Imports.ViewFrame() != Frame + 1) settings.Reset = 1;
    return settings;
}

void UrpHistory::Commit(WorldDraws& draws, radray::RDGTextureHandle output) {
    draws.Graph.MarkOutput(output);
    Read ^= 1u;
    Remember(draws);
}

void UrpViewHistory::Remember(const WorldDraws& draws) {
    Frame = draws.Imports.ViewFrame();
    View = *draws.Shared.View;
}
}  // namespace luciora
