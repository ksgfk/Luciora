#include <luciora/pipeline/urp_media.h>

#include <luciora/pipeline/kernel_pass.h>

namespace luciora {
bool UrpMedia::Record(SrpShaderLibrary& library, WorldDraws& draws, radray::gpu::Sampler* linear, std::optional<UrpHistory>& history, radray::RDGTextureHandle occluders) {
    auto& imports = draws.Imports;
    if (imports.Scene.FogStrength <= 0.f) {
        if (draws.Input.Frame.flags & LC_WORLD_MAIN) history.reset();
        imports.Scene.FogVolume = imports.GgxEnergy;
        return true;
    }
    constexpr uint32_t kX = 160, kY = 90, kZ = 64;
    if (!UrpHistory::Ensure(history, draws, kX, kY, kZ)) return false;
    const auto* material = library.Builtin("luciora:urp_lighting");
    if (!material) return false;
    const auto* inject = material->Find("luciora:froxel_light", 0);
    const auto* integrate = material->Find("luciora:froxel_integrate", 0);
    if (!inject || !integrate) return false;
    const auto reprojection = history->Reproject(draws);
    // Volumes are written in full by the compute dispatch. The reset variant has no
    // history SRV and never attempts a 2D zero upload to an uninitialized volume.
    const auto variant = inject->FindVariant(occluders.IsValid()
                                                  ? (reprojection.Reset ? "HISTORY=RESET_DEPTH" : "HISTORY=BLEND_DEPTH")
                                                  : (reprojection.Reset ? "HISTORY=RESET" : "HISTORY=BLEND"));
    if (!variant) return false;
    const auto read = reprojection.Reset ? radray::RDGTextureHandle{} : draws.Graph.ImportPersistentOwned(history->Images[history->Read]);
    const auto write = draws.Graph.ImportPersistentOwned(history->Images[history->Read ^ 1u]);
    using radray::gpu::TextureDimension;
    using radray::gpu::TextureUse;
    const radray::RDGTextureViewDescriptor volume{.Dim = TextureDimension::Dim3D};
    const radray::RDGTextureViewDescriptor shadow{.Dim = TextureDimension::Dim2D};
    const KernelPass::Binding view{.Name = "PerView", .Buffer = imports.WorldViewBuffer(draws.Width, draws.Height)};
    const KernelPass::Binding scattering{.Name = "Scattering", .Texture = write, .View = volume};
    const radray::array inputs{view, scattering, KernelPass::Binding{.Name = "UrpWaveField", .Texture = imports.Scene.WaveField},
                               KernelPass::Binding{.Name = "HistoryGrid", .Texture = read, .View = volume},
                               KernelPass::Binding{.Name = "Occluders", .Texture = occluders},
                               KernelPass::Binding{.Name = "UrpShadowMap", .Texture = imports.Scene.ShadowMap, .View = shadow},
                               KernelPass::Binding{.Name = "UrpPointShadows", .Texture = imports.Scene.PointShadows, .View = shadow},
                               KernelPass::Binding{.Name = "UrpCloudExtinction", .Texture = imports.Scene.CloudExtinction},
                               KernelPass::Binding{.Name = "UrpTransmission", .Texture = imports.Scene.Transmission}, KernelPass::Binding{.Name = "UrpTransmissionMoment", .Texture = imports.Scene.TransmissionMoment},
                               KernelPass::Binding{.Name = "UrpLights", .Buffer = imports.Scene.Lights, .Stride = sizeof(lc_world_light)},
                               KernelPass::Binding{.Name = "UrpWorldVolume", .Buffer = imports.Scene.Volume, .Stride = sizeof(uint32_t)},
                               KernelPass::Binding{.Name = "UrpLightGrid", .Buffer = imports.Scene.LightGrid, .Stride = sizeof(uint32_t)},
                               KernelPass::Binding{.Name = "LinearClampSampler", .Sampler = linear}};
    auto push = reprojection.Reset ? std::span<const radray::byte>{} : std::as_bytes(std::span{&reprojection, 1});
    auto pass = KernelPass::Create(library, *inject, *variant, inputs, push);
    if (!pass || !std::move(*pass).AddCompute(draws.Graph, "Urp.FroxelLighting", {kX / 8, (kY + 3) / 4, kZ / 4})) return false;
    imports.Scene.FogVolume = draws.Graph.CreateTexture({.Dim = TextureDimension::Dim2D, .Width = kX * 8, .Height = kY * 8, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = radray::gpu::TextureFormat::RGBA16_FLOAT, .Usage = TextureUse::UnorderedAccess | TextureUse::Resource});
    const radray::array scan{view, scattering, KernelPass::Binding{.Name = "UrpWorldVolume", .Buffer = imports.Scene.Volume, .Stride = sizeof(uint32_t)},
                               KernelPass::Binding{.Name = "Integrated", .Texture = imports.Scene.FogVolume}};
    auto prefix = KernelPass::Create(library, *integrate, 0, scan);
    if (!prefix || !std::move(*prefix).AddCompute(draws.Graph, "Urp.FroxelIntegration", {kX / 8, (kY + 7) / 8, 1})) return false;
    history->Commit(draws, write);
    return true;
}
}  // namespace luciora
