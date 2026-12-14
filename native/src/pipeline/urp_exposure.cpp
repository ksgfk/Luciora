#include <luciora/pipeline/urp_exposure.h>

#include <algorithm>
#include <span>
#include <utility>
#include <luciora/pipeline/kernel_pass.h>

namespace luciora {
UrpExposure::UrpExposure(radray::array<radray::IntrusivePtr<radray::GpuTexture>, 2> images)
    : _images(std::move(images)) {}

std::optional<UrpExposure> UrpExposure::Create(radray::gpu::Device& device) {
    using radray::gpu::TextureUse;
    radray::array<radray::IntrusivePtr<radray::GpuTexture>, 2> images;
    for (auto& image : images) {
        image = radray::GpuTexture::Create(device, {.Dim = radray::gpu::TextureDimension::Dim2D, .Width = 1, .Height = 1, .Format = radray::gpu::TextureFormat::R32_FLOAT, .Usage = TextureUse::Resource | TextureUse::UnorderedAccess | TextureUse::CopyDestination}).Release();
        if (!image) return {};
    }
    return UrpExposure(std::move(images));
}

bool UrpExposure::Build(SrpShaderLibrary& library, const MaterialArchetype& material, radray::RDGBuilder& graph, radray::RDGTextureHandle scene,
                        radray::RDGTextureHandle previous, radray::RDGTextureHandle output, float seconds, bool reset) {
    using radray::gpu::BufferUse;
    const auto* clear = material.Find("luciora:cluster_clear", 0);
    const auto* histogram = material.Find("luciora:histogram", 0);
    const auto* adapt = material.Find("luciora:exposure", 0);
    const auto image = graph.GetTextureDescriptor(scene);
    if (!clear || !histogram || !adapt || !image) return false;
    const auto bins = graph.CreateBuffer({.Size = 256 * sizeof(uint32_t), .Usage = BufferUse::UnorderedAccess | BufferUse::Resource});
    const KernelPass::Binding words{.Name = "GridOutput", .Buffer = bins, .Stride = sizeof(uint32_t)};
    auto zero = KernelPass::Create(library, *clear, 0, {&words, 1});
    if (!zero || !std::move(*zero).AddCompute(graph, "Urp.ClearHistogram", {1, 1, 1})) return false;
    KernelPass::Binding target{.Name = "Histogram", .Buffer = bins, .Stride = sizeof(uint32_t)};
    target.ReadWrite = true;
    const radray::array inputs{KernelPass::Binding{.Name = "Radiance", .Texture = scene}, target};
    auto gather = KernelPass::Create(library, *histogram, 0, inputs);
    if (!gather || !std::move(*gather).AddCompute(graph, "Urp.LuminanceHistogram", {(image->Width + 31) / 32, (image->Height + 31) / 32, 1})) return false;
    struct Parameters {
        float Delta;
        uint32_t Reset;
        float MinEv, MaxEv;
    };
    const Parameters params{seconds, uint32_t(reset), -1.5f, 2.75f};
    target.ReadWrite = false;
    const radray::array bindings{target, KernelPass::Binding{.Name = "LastExposure", .Texture = previous},
                                 KernelPass::Binding{.Name = "CurrentExposure", .Texture = output}};
    auto integrate = KernelPass::Create(library, *adapt, 0, bindings, std::as_bytes(std::span{&params, 1}));
    return integrate && std::move(*integrate).AddCompute(graph, "Urp.EyeAdaptation", {1, 1, 1});
}

radray::RDGTextureHandle UrpExposure::Meter(SrpShaderLibrary& library, WorldDraws& draws, radray::RDGTextureHandle scene) {
    const auto* material = library.Builtin("luciora:urp_lighting");
    if (!material) return {};
    const auto now = std::chrono::steady_clock::now();
    const auto previous = draws.Imports.Import(_images[_read]);
    const auto output = draws.Imports.Import(_images[_read ^ 1], true);
    const auto frame = draws.Imports.ViewFrame();
    const auto environment = draws.Shared.View->environment;
    const bool reset = frame != _frame + 1 || _environment != environment;
    const float seconds = std::clamp(std::chrono::duration<float>(now - _last).count(), 0.f, .25f);
    if (!Build(library, *material, draws.Graph, scene, previous, output, seconds, reset)) return {};
    draws.Graph.MarkOutput(output);
    _last = now;
    _frame = frame;
    _environment = environment;
    _read ^= 1;
    return output;
}
}  // namespace luciora
