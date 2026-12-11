#include <luciora/graph/world_view_globals.h>

#include <algorithm>
#include <Eigen/LU>
#include <luciora/graph/resource_uploads.h>

namespace luciora {
PerViewUniforms WorldViewGlobals::Build(const lc_world_state& camera, uint32_t width, uint32_t height,
                                        uint32_t outputWidth, uint32_t outputHeight, uint32_t frameIndex, const float* previous) {
    PerViewUniforms view{};
    view.Camera = camera;
    const auto projection = Eigen::Map<const Eigen::Matrix4f>(camera.projection);
    const Eigen::Matrix4f viewProj = projection * Eigen::Map<const Eigen::Matrix4f>(camera.view_rotation);
    auto inverse = [](const Eigen::Matrix4f& matrix, float* target) {
        Eigen::Map<Eigen::Matrix4f> out(target);
        bool invertible = false;
        matrix.computeInverseWithCheck(out, invertible);
        if (!invertible) out.setIdentity();
    };
    inverse(projection, view.InvProjection);
    inverse(viewProj, view.InvViewProj);
    std::copy_n(camera.projection, 16, view.UnjitteredProjection);
    std::copy_n(viewProj.data(), 16, view.ViewProj);
    std::copy_n(previous ? previous : view.ViewProj, 16, view.PrevViewProj);
    const auto extent = [](float* target, uint32_t w, uint32_t h) {
        target[0] = float(std::max(1u, w));
        target[1] = float(std::max(1u, h));
        target[2] = 1.f / target[0];
        target[3] = 1.f / target[1];
    };
    extent(view.ViewportRect, width, height);
    extent(view.OutputRect, outputWidth ? outputWidth : width, outputHeight ? outputHeight : height);
    view.FrameIndex = frameIndex;
    return view;
}

lc_world_state WorldViewGlobals::TerrainCamera(const lc_terrain_view_desc& view) {
    lc_world_state camera{};
    std::copy_n(view.projection, 16, camera.projection);
    std::copy_n(view.view, 16, camera.view_rotation);
    Eigen::Map<Eigen::Matrix4f> inverse(camera.inverse_view_rotation);
    inverse = Eigen::Map<const Eigen::Matrix4f>(view.view).transpose();
    std::copy_n(view.camera_block, 3, camera.camera_block);
    std::copy_n(view.camera_fraction, 3, camera.camera_fraction);
    std::copy_n(view.fog_color, 4, camera.fog_color);
    std::copy_n(view.fog_distances, 4, camera.fog_distances);
    return camera;
}

WorldViewGlobals WorldViewGlobals::Reflect(const radray::ShaderAsset& asset, const radray::shader::ShaderVariantTargetInterfaceDesc& iface) {
    WorldViewGlobals result;
    auto active = [&](std::string_view name, radray::gpu::BindingKind kind) -> std::optional<uint32_t> {
        auto loc = asset.FindBinding(name);
        if (!loc || loc->Kind != kind || loc->Count != 1 || loc->Reference.GroupSlot != 0 ||
            loc->BufferByteSize > sizeof(PerViewUniforms) || std::ranges::find(iface.ActiveBindings, loc->Reference) == iface.ActiveBindings.end()) return {};
        return loc->Reference.BindingId;
    };
    result.PerView = active("PerView", radray::gpu::BindingKind::CBuffer);
    constexpr std::string_view kSamplers[]{"LinearClampSampler", "NearestClampSampler", "LightmapSampler"};
    for (size_t i = 0; i < result.Samplers.size(); ++i)
        result.Samplers[i] = active(kSamplers[i], radray::gpu::BindingKind::Sampler);
    return result;
}

bool WorldViewGlobals::Bind(FrameParameterBindings& bindings, radray::RDGPrepareContext& ctx, radray::RDGBufferHandle buffer) const {
    auto& group = bindings.Group(0);
    const auto missing = [&](uint32_t slot) {
        return std::ranges::find(group, slot, &radray::TransientParameterBinding::BindingId) == group.end();
    };
    if (PerView && missing(*PerView)) {
        if (!buffer.IsValid()) return false;
        group.push_back(FrameConstantBinding(*PerView, ctx.ResolveBuffer(buffer)));
    }
    constexpr uint32_t kSamplerBits[]{28u, 0u, 44u};
    for (size_t i = 0; i < Samplers.size(); ++i) {
        if (!Samplers[i] || !missing(*Samplers[i])) continue;
        auto* sampler = GetTextureSampler(ctx.GetSlot().GetDevice(), kSamplerBits[i], {0, 1, 1000.f, 1});
        if (!sampler) return false;
        group.push_back({*Samplers[i], 0, sampler});
    }
    return true;
}
}  // namespace luciora
