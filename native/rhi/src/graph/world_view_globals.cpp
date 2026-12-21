#include <luciora/graph/world_view_globals.h>

#include <algorithm>
#include <cmath>
#include <Eigen/LU>
#include <luciora/graph/resource_uploads.h>

namespace luciora {
namespace {
radray::array<float, 2> ProjectionJitter(uint32_t frameIndex, bool upscale) {
    radray::array<float, 2> jitter{};
    // A zero-mean stratified cycle. Projection and its inverse move together; history is in pixel-center space.
    static constexpr radray::array<radray::array<int, 2>, 8> kPattern{{{1, -3}, {-1, 3}, {5, 1}, {-3, -5}, {-5, 5}, {-7, -1}, {3, 7}, {7, -7}}};
    const auto& offset = kPattern[frameIndex % kPattern.size()];
    jitter[0] = float(offset[0]) / 16.f;
    jitter[1] = float(offset[1]) / 16.f;
    if (upscale) {
        // Stratify each of the eight strata again at reduced resolution. Each
        // short sequence remains centred, all 32 subpixel locations are distinct.
        static constexpr radray::array<radray::array<int, 2>, 4> kRefine{{{1, -3}, {-3, -1}, {-1, 3}, {3, 1}}};
        const auto& refine = kRefine[(frameIndex / kPattern.size()) % kRefine.size()];
        jitter[0] += float(refine[0]) * (frameIndex & 1u ? 1.f : -1.f) / 64.f;
        jitter[1] += float(refine[1]) * (frameIndex & 2u ? 1.f : -1.f) / 64.f;
    }
    return jitter;
}
}  // namespace

TemporalReprojection TemporalReprojection::Between(const luciora_gpu_world_state& camera, const luciora_gpu_world_state& previous) {
    TemporalReprojection settings{};
    float distanceSq = 0.f;
    float facing = 0.f;
    for (uint32_t i = 0; i < 3; ++i) {
        const auto shift = int64_t(camera.camera_block[i]) - previous.camera_block[i];
        settings.Translation[i] = float(shift) + (camera.camera_fraction[i] - previous.camera_fraction[i]);
        distanceSq += settings.Translation[i] * settings.Translation[i];
        facing += camera.view_rotation[4 * i + 2] * previous.view_rotation[4 * i + 2];
    }
    settings.Reset = previous.environment != camera.environment || previous.medium != camera.medium ||
                     facing < .80f || distanceSq > 144.f || std::abs(camera.projection[5] - previous.projection[5]) > .20f ||
                     std::abs(camera.flash[3] - previous.flash[3]) > .18f ||
                     std::abs(camera.rainfall - previous.rainfall) > .25f || std::cos(camera.sky_angles[0] - previous.sky_angles[0]) < .985f;
    return settings;
}

PerViewUniforms WorldViewGlobals::Build(const luciora_gpu_world_state& camera, uint32_t width, uint32_t height,
                                        uint32_t outputWidth, uint32_t outputHeight, uint32_t frameIndex, const float* previous, bool temporal, const UrpLighting* lighting) {
    PerViewUniforms view{};
    view.Camera = camera;
    Eigen::Map<Eigen::Matrix4f> projection(view.Camera.projection);
    if (temporal) {
        const bool upscale = outputWidth > width || outputHeight > height;
        const auto jitter = ProjectionJitter(frameIndex, upscale);
        std::copy(jitter.begin(), jitter.end(), view.JitterOffset);
        // Radiance, reflection, clouds and scattering histories retain the
        // raster sample phase. TAAU and motion vectors use unjittered UVs.
        if (previous) view.PreviousJitter = ProjectionJitter(frameIndex - 1, upscale);
        projection.row(0) += projection.row(3) * (2.f * view.JitterOffset[0] / float(std::max(1u, width)));
        projection.row(1) += projection.row(3) * (2.f * view.JitterOffset[1] / float(std::max(1u, height)));
    }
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
    view.Lighting = lighting ? *lighting : UrpLighting::Evaluate(camera);
    return view;
}

luciora_gpu_world_state WorldViewGlobals::TerrainCamera(const luciora_gpu_terrain_view_desc& view) {
    luciora_gpu_world_state camera{};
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
    result.Parts = active("UrpParts", radray::gpu::BindingKind::StructuredBuffer);
    result.Lights = active("UrpLights", radray::gpu::BindingKind::StructuredBuffer);
    result.Volume = active("UrpWorldVolume", radray::gpu::BindingKind::StructuredBuffer);
    result.LightGrid = active("UrpLightGrid", radray::gpu::BindingKind::StructuredBuffer);
    result.PointShadows = active("UrpPointShadows", radray::gpu::BindingKind::Texture);
    result.Transmission = active("UrpTransmission", radray::gpu::BindingKind::Texture);
    result.TransmissionMoment = active("UrpTransmissionMoment", radray::gpu::BindingKind::Texture);
    result.CloudExtinction = active("UrpCloudExtinction", radray::gpu::BindingKind::Texture);
    result.SkyView = active("UrpSkyView", radray::gpu::BindingKind::Texture);
    result.Aerial = active("UrpAerialLut", radray::gpu::BindingKind::Texture);
    result.FogVolume = active("UrpFogVolume", radray::gpu::BindingKind::Texture);
    result.DepthPyramid = active("UrpDepthPyramid", radray::gpu::BindingKind::Texture);
    result.GgxEnergy = active("UrpGgxEnergy", radray::gpu::BindingKind::Texture);
    result.WaveField = active("UrpWaveField", radray::gpu::BindingKind::Texture);
    result.ShadowMap = active("UrpShadowMap", radray::gpu::BindingKind::Texture);
    result.OpaqueScene = active("UrpOpaqueScene", radray::gpu::BindingKind::Texture);
    result.SkyProbe = active("UrpSkyProbe", radray::gpu::BindingKind::Texture);
    constexpr std::string_view kSamplers[]{"LinearClampSampler", "NearestClampSampler", "LightmapSampler"};
    for (size_t i = 0; i < result.Samplers.size(); ++i)
        result.Samplers[i] = active(kSamplers[i], radray::gpu::BindingKind::Sampler);
    return result;
}

radray::gpu::TextureView* WorldViewGlobals::TextureView2D(radray::RDGPrepareContext& ctx, radray::RDGTextureHandle texture) {
    if (!texture.IsValid()) return nullptr;
    // RDG resolves a resource view to depth for D32 or color for the shared dormant binding.
    return ctx.ResolveView(texture, radray::RDGTextureViewDescriptor{.Dim = radray::gpu::TextureDimension::Dim2D}).Get();
}

radray::gpu::TextureView* WorldViewGlobals::OpaqueView(radray::RDGPrepareContext& ctx, radray::RDGTextureHandle scene) {
    if (!scene.IsValid()) return nullptr;
    return ctx.ResolveView(scene, radray::RDGTextureViewDescriptor{
                                      .Dim = radray::gpu::TextureDimension::Dim2D, .Range = {0, 1, 0, 1, radray::gpu::TextureAspect::Color}})
        .Get();
}

WorldViewInputs WorldViewGlobals::Import(FrameTextureImports& imports, uint32_t width, uint32_t height) const {
    WorldViewInputs inputs{};
    if (PerView) inputs.PerView = imports.WorldViewBuffer(width, height);
    if (Parts) inputs.Parts = imports.Parts;
    if (Lights) inputs.Lights = imports.Scene.Lights;
    if (Volume) inputs.Volume = imports.Scene.Volume;
    if (LightGrid) inputs.LightGrid = imports.Scene.LightGrid;
    if (PointShadows) inputs.PointShadows = imports.Scene.PointShadows;
    if (Transmission) inputs.Transmission = imports.Scene.Transmission;
    if (TransmissionMoment) inputs.TransmissionMoment = imports.Scene.TransmissionMoment;
    if (CloudExtinction) inputs.CloudExtinction = imports.Scene.CloudExtinction;
    if (SkyView) inputs.SkyView = imports.Scene.SkyView;
    if (Aerial) inputs.Aerial = imports.Scene.Aerial;
    if (FogVolume) inputs.FogVolume = imports.Scene.FogVolume;
    if (DepthPyramid) inputs.DepthPyramid = imports.Scene.DepthPyramid;
    if (GgxEnergy) inputs.GgxEnergy = imports.GgxEnergy;
    if (WaveField) inputs.WaveField = imports.Scene.WaveField;
    if (ShadowMap) inputs.ShadowMap = imports.Scene.ShadowMap;
    if (OpaqueScene) inputs.OpaqueScene = imports.Scene.OpaqueScene;
    if (SkyProbe) inputs.SkyProbe = imports.Scene.SkyProbe;
    return inputs;
}

bool WorldViewGlobals::Bind(FrameParameterBindings& bindings, radray::RDGPrepareContext& ctx, const WorldViewInputs& inputs) const {
    auto& group = bindings.Group(0);
    const auto missing = [&](uint32_t slot) {
        return std::ranges::find(group, slot, &radray::TransientParameterBinding::BindingId) == group.end();
    };
    if (PerView && missing(*PerView)) {
        if (!inputs.PerView.IsValid()) return false;
        group.push_back(FrameConstantBinding(*PerView, ctx.ResolveBuffer(inputs.PerView)));
    }
    const auto structured = [&](std::optional<uint32_t> slot, radray::RDGBufferHandle handle, uint32_t stride) {
        if (!slot || !missing(*slot)) return true;
        if (!handle.IsValid()) return false;
        const auto slice = ctx.ResolveBuffer(handle);
        group.push_back({*slot, 0, radray::gpu::ShaderBufferBinding{slice.Buffer.Get(), {slice.Offset, slice.Size}, stride}});
        return true;
    };
    if (!structured(Parts, inputs.Parts, sizeof(luciora_gpu_world_part)) || !structured(Lights, inputs.Lights, sizeof(luciora_gpu_world_light)) || !structured(LightGrid, inputs.LightGrid, sizeof(uint32_t)) ||
        !structured(Volume, inputs.Volume, sizeof(uint32_t))) return false;
    const auto texture = [&](std::optional<uint32_t> slot, radray::RDGTextureHandle handle, auto resolve) {
        if (!slot || !missing(*slot)) return true;
        auto* view = resolve(ctx, handle);
        if (!view) return false;
        group.push_back({*slot, 0, view});
        return true;
    };
    if (!texture(PointShadows, inputs.PointShadows, TextureView2D) ||
        !texture(Transmission, inputs.Transmission, TextureView2D) ||
        !texture(TransmissionMoment, inputs.TransmissionMoment, TextureView2D) ||
        !texture(CloudExtinction, inputs.CloudExtinction, TextureView2D) ||
        !texture(SkyView, inputs.SkyView, TextureView2D) ||
        !texture(Aerial, inputs.Aerial, TextureView2D) ||
        !texture(FogVolume, inputs.FogVolume, TextureView2D) ||
        !texture(DepthPyramid, inputs.DepthPyramid, TextureView2D) ||
        !texture(GgxEnergy, inputs.GgxEnergy, OpaqueView) ||
        !texture(WaveField, inputs.WaveField, OpaqueView) ||
        !texture(ShadowMap, inputs.ShadowMap, TextureView2D) ||
        !texture(OpaqueScene, inputs.OpaqueScene, OpaqueView) ||
        !texture(SkyProbe, inputs.SkyProbe, TextureView2D)) return false;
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
