#include <luciora/pipeline/urp_atmosphere.h>

#include <span>
#include <string_view>
#include <utility>
#include <radray/types.h>
#include <luciora/pipeline/kernel_pass.h>

namespace luciora {
bool UrpAtmosphere::Prefilter(SrpShaderLibrary& library, const SrpMaterialPass& program, radray::RDGBuilder& graph,
                              radray::RDGTextureHandle probe, radray::RDGBufferHandle view, radray::gpu::Sampler* linear) {
    const auto desc = graph.GetTextureDescriptor(probe);
    if (!desc || desc->Width != desc->Height || desc->Width < (1u << (kProbeLevels - 1)) || desc->MipLevels != kProbeLevels) return false;
    // Every integration reads the original radiance. Convolving the previous
    // level would accumulate several GGX lobes, especially at grazing angles.
    const auto disk = [&](std::string_view name, uint32_t mip) {
        return KernelPass::Binding{.Name = name, .Texture = probe,
            .View = {.Dim = radray::gpu::TextureDimension::Dim2D,
                     .Range = {.ArrayLayerCount = 1, .BaseMipLevel = mip, .MipLevelCount = 1, .Aspects = radray::gpu::TextureAspect::Color}}};
    };
    constexpr radray::array<uint32_t, kProbeLevels - 1> kPairs{8, 16, 24, 48, 80};
    for (uint32_t level = 1; level < kProbeLevels; ++level) {
        const auto extent = desc->Width >> level;
        struct Settings {
            uint32_t Level, Pairs;
            float InverseWidth, InverseHeight;
        };
        const Settings params{level, kPairs[level - 1], 1.f / float(extent), 1.f / float(extent)};
        const radray::array bindings{KernelPass::Binding{.Name = "PerView", .Buffer = view},
                                     KernelPass::Binding{.Name = "LinearClampSampler", .Sampler = linear},
                                     disk("SkyDisk", 0), disk("FilteredDisk", level)};
        const auto count = (extent + 7) / 8;
        auto pass = KernelPass::Create(library, program, 0, bindings, std::as_bytes(std::span{&params, 1}));
        if (!pass || !std::move(*pass).AddCompute(graph, "Urp.PrefilterSky", {count, count, 1u})) return false;
    }
    return true;
}

bool UrpAtmosphere::Record(SrpShaderLibrary& library, WorldDraws& draws, radray::gpu::Sampler* linear,
                           radray::IntrusivePtr<radray::GpuTexture>& columns) {
    auto& imports = draws.Imports;
    imports.Scene.CloudExtinction = imports.GgxEnergy;
    const bool end = draws.Shared.View && draws.Shared.View->environment == LC_WORLD_ENV_END;
    if ((draws.Input.Frame.flags & LC_WORLD_MAIN) && (!draws.Shared.View || draws.Shared.View->environment != LC_WORLD_ENV_SURFACE))
        columns.Reset();
    if (!draws.Shared.View || (!end && draws.Shared.View->environment != LC_WORLD_ENV_SURFACE)) {
        // The non-atmospheric shader branches never sample these descriptors.
        imports.Scene.SkyView = imports.Scene.Aerial = imports.GgxEnergy;
        return true;
    }
    const auto* material = library.Builtin("luciora:urp_lighting");
    if (!material) return false;
    auto& graph = draws.Graph;
    const auto allocate = [&](uint32_t width, uint32_t height) {
        using radray::gpu::TextureUse;
        return graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = width, .Height = height, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = radray::gpu::TextureFormat::RGBA16_FLOAT, .Usage = TextureUse::UnorderedAccess | TextureUse::Resource});
    };
    const auto view = imports.WorldViewBuffer(draws.Width, draws.Height);
    if (end) {
        const auto* shader = material->Find("luciora:end_nebula", 0);
        if (!shader) return false;
        imports.Scene.Aerial = imports.GgxEnergy;
        imports.Scene.SkyView = allocate(256, 256);
        const radray::array bindings{KernelPass::Binding{.Name = "PerView", .Buffer = view},
                                     KernelPass::Binding{.Name = "Result", .Texture = imports.Scene.SkyView}};
        auto pass = KernelPass::Create(library, *shader, 0, bindings);
        return pass && std::move(*pass).AddCompute(graph, "Urp.EndNebula", {32, 32, 1});
    }
    // Project the cloud field once. The sky march can still be hidden by
    // foreground geometry while light from the same field reaches the scene.
    if ((draws.Shared.View->flags & LC_WORLD_VIEW_CLOUDS) && imports.Lighting.Direction[1] > .035f) {
        constexpr uint32_t kSize = 256;
        const auto* shader = material->Find("luciora:cloud_extinction", 0);
        if (!shader) return false;
        imports.Scene.CloudExtinction = allocate(kSize, kSize);
        const radray::array bindings{KernelPass::Binding{.Name = "PerView", .Buffer = view},
                                     KernelPass::Binding{.Name = "Result", .Texture = imports.Scene.CloudExtinction}};
        auto pass = KernelPass::Create(library, *shader, 0, bindings);
        if (!pass || !std::move(*pass).AddCompute(graph, "Urp.CloudExtinction", {kSize / 8, kSize / 8, 1})) return false;
    }
    if (!columns) {
        using radray::gpu::TextureUse;
        const radray::GpuTextureDescriptor desc{.Dim = radray::gpu::TextureDimension::Dim2D, .Width = 256, .Height = 64,
                                                .Format = radray::gpu::TextureFormat::RGBA16_FLOAT,
                                                .Usage = TextureUse::UnorderedAccess | TextureUse::Resource};
        columns = radray::GpuTexture::Create(imports.Slot().GetDevice(), desc).Release();
        if (!columns) return false;
    }
    const auto transmittance = imports.Import(columns, true);
    constexpr uint32_t kMultipleSize = 32;
    const auto multiple = allocate(kMultipleSize, kMultipleSize);
    imports.Scene.SkyView = allocate(192, 108);
    imports.Scene.Aerial = allocate(256, 256);
    const auto run = [&](std::string_view mode, std::string_view name, radray::RDGTextureHandle result, uint32_t x, uint32_t y) {
        const auto* shader = material->Find(mode, 0);
        if (!shader) return false;
        const radray::array bindings{KernelPass::Binding{.Name = "PerView", .Buffer = view},
                                     KernelPass::Binding{.Name = "LinearClampSampler", .Sampler = linear},
                                     KernelPass::Binding{.Name = "TransmittanceLUT", .Texture = transmittance},
                                     KernelPass::Binding{.Name = "MultiScatteringLUT", .Texture = multiple},
                                     KernelPass::Binding{.Name = "Result", .Texture = result}};
        auto pass = KernelPass::Create(library, *shader, 0, bindings);
        return pass && std::move(*pass).AddCompute(graph, name, {x, y, 1});
    };
    // Only a submitted integral can serve future frames. Importing the
    // texture holds its lifetime even if the next view changes dimensions.
    if (columns->GetSubmittedStates().UniformState() == radray::gpu::TextureSyncState::Undefined()) {
        if (!run("luciora:transmittance", "Urp.TransmittanceLUT", transmittance, 32, 8)) return false;
        graph.MarkOutput(transmittance);
    }
    return run("luciora:multi_scattering", "Urp.MultiScatteringLUT", multiple, kMultipleSize, kMultipleSize) &&
           run("luciora:sky_view", "Urp.SkyViewLUT", imports.Scene.SkyView, 24, 14) &&
           run("luciora:aerial", "Urp.AerialPerspectiveLUT", imports.Scene.Aerial, 4, 4);
}
}  // namespace luciora
