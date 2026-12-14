#include <luciora/pipeline/world_oit.h>

#include <limits>
#include <radray/logger.h>
#include <radray/gpu/tiled_pass.h>

namespace luciora {
namespace {
enum Attachment : uint32_t { Color,
                             Depth,
                             RawBounds,
                             CulledBounds,
                             Trans0,
                             Trans1,
                             Accumulation,
                             Count };
constexpr std::string_view kNames[] = {"Bounds", "DepthBoundsCull", "Transmittance", "Accumulate", "Composite"};
}  // namespace

radray::shared_ptr<const radray::gpu::TiledPassLayout> WorldOit::CreateLayout(radray::gpu::Device& device,
                                                                              radray::gpu::TextureFormat color, radray::gpu::TextureFormat depth) {
    using radray::gpu::LoadAction;
    using radray::gpu::StoreAction;
    using radray::gpu::TextureFormat;
    using radray::gpu::TextureAspect;
    const auto extension = device.GetExtension<radray::gpu::TiledPassExtension>();
    if (!extension) return {};
    radray::gpu::TiledPassLayoutDesc topology;
    // Minecraft 26.4 stores unnormalized distances and additive optical depths.
    topology.Attachments = {{color, 1, LoadAction::Load}, {depth, 1, LoadAction::Load}, {TextureFormat::RGBA32_FLOAT, 1, LoadAction::Clear, StoreAction::Discard}, {TextureFormat::RGBA32_FLOAT, 1, LoadAction::DontCare, StoreAction::Discard}, {TextureFormat::RGBA16_FLOAT, 1, LoadAction::Clear, StoreAction::Discard}, {TextureFormat::RGBA16_FLOAT, 1, LoadAction::Clear, StoreAction::Discard}, {TextureFormat::RGBA16_FLOAT, 1, LoadAction::Clear, StoreAction::Discard}};
    const auto output = [](Attachment a) { return radray::gpu::TiledAttachmentReference{a, TextureAspect::Color, false}; };
    const auto input = [](Attachment a) { return radray::gpu::TiledAttachmentReference{a, TextureAspect::Color, true}; };
    const radray::gpu::TiledAttachmentReference test{Depth, TextureAspect::Depth, true}, write{Depth, TextureAspect::Depth, false};
    topology.Stages = {
        {.Colors = {output(RawBounds)}, .DepthStencil = test},
        {.Colors = {output(CulledBounds)}, .Inputs = {input(RawBounds)}, .DepthStencil = write},
        {.Colors = {output(Trans0), output(Trans1)}, .Inputs = {input(CulledBounds)}, .DepthStencil = test},
        {.Colors = {output(Accumulation)}, .Inputs = {input(CulledBounds), {}, input(Trans0), input(Trans1)}, .DepthStencil = test},
        {.Colors = {output(Color)}, .Inputs = {input(CulledBounds), input(Accumulation), input(Trans0), input(Trans1)}, .DepthStencil = write}};
    auto layout = extension->CreateTiledPassLayout(topology, "World.Oit").Release();
    if (layout) {
        RADRAY_DEBUG_LOG("World.Oit: {} stages, native tiled={}, transient attachments=5", topology.Stages.size(), layout->IsNativeTiled());
    }
    return layout;
}

bool WorldOit::Record(WorldDraws& draws, SrpShaderLibrary& library, const radray::shared_ptr<const radray::gpu::TiledPassLayout>& layout,
                      RasterPassPlan::Target color, RasterPassPlan::Target depth) {
    using radray::gpu::TextureUse;
    radray::array<RasterPassPlan::Target, Count> attachments{color, depth};
    for (uint32_t i = RawBounds; i < Count; ++i) {
        auto& target = attachments[i];
        const auto& spec = layout->GetDescription().Attachments[i];
        target.Local = draws.Local(spec.Format, TextureUse::RenderTarget | TextureUse::PixelLocal, true);
        target.Clear = spec.Load == radray::gpu::LoadAction::Clear;
    }
    attachments[RawBounds].Value = {{-std::numeric_limits<float>::max(), 0.f, 0.f, 0.f}};
    auto* tiled = TiledRasterPlan::Create(draws.Imports.Slot(), *draws.Input.Memory, draws.Input.Owner, draws.Area, layout, attachments,
                                          draws.Urp ? "Urp.Oit" : "Vanilla.Oit", kNames, true);
    if (!tiled) return false;
    const auto stage = [&](uint32_t index, TerrainPass phase) {
        auto& pass = *tiled->Stages[index];
        const auto offset = 100u * (phase - OitBounds);
        if (!draws.Terrain(pass, phase)) return false;
        for (auto queue : {OitFeatures, OitBorder, OitWeather, OitClouds})
            if (!draws.Queue(pass, queue, offset)) return false;
        draws.FinishStage(pass);
        return true;
    };
    if (!stage(0, OitBounds) || !stage(2, OitTransmittance) || !stage(3, OitAccumulate)) return false;
    const auto* material = library.Builtin("luciora:world_kernels");
    if (!material) return false;
    const auto make = [&](std::string_view mode, std::span<const KernelPass::Binding> bindings) {
        const auto* pass = material->Find(mode, 0);
        return pass ? KernelPass::Create(library, *pass, 0, bindings) : std::optional<KernelPass>{};
    };
    const KernelPass::Binding bounds{.Name = "Bounds", .Input = 0};
    const radray::array cullInputs{bounds, KernelPass::Binding{.Name = "PerView", .Buffer = draws.Imports.WorldViewBuffer(draws.Width, draws.Height)}};
    const radray::array compositeInputs{bounds, KernelPass::Binding{.Name = "Accumulation", .Input = 1}, KernelPass::Binding{.Name = "Bins1", .Input = 3}};
    auto blit = make("luciora:blit_depth_bounds", {&bounds, 1});
    auto cull = make("luciora:oit_depth_bounds_cull", cullInputs);
    auto composite = make("luciora:oit_composite", compositeInputs);
    if (!blit || !cull || !composite) return false;
    blit->DeclareFullColorOverwrite(CulledBounds);
    radray::array depthBounds{std::move(*blit), std::move(*cull)};
    radray::array<std::span<KernelPass>, 5> kernels{};
    kernels[1] = depthBounds;
    kernels[4] = {&*composite, 1};
    return tiled->Replay(draws.Graph, draws.Imports, draws.Shared.Timestamps, draws.Shared.Instances, draws.Shared.Indirect, kernels);
}
}  // namespace luciora
