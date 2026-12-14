#include <luciora/pipeline/urp_visibility.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <utility>

namespace luciora {
bool UrpVisibility::Supports(const lc_world_terrain* terrain) {
    if (!terrain || !(terrain->stage_mask & ((1u << Solid) | (1u << Cutout)))) return false;
    for (auto stage : {Solid, Cutout}) {
        if (!(terrain->stage_mask & (1u << stage))) continue;
        auto* pipeline = terrain->stages[stage].pipeline;
        if (!pipeline || !pipeline->Impl->SelectGeometryPass()) return false;
    }
    return true;
}

namespace {
bool CullTerrain(SrpShaderLibrary& library, WorldDraws& draws, std::span<RasterPassPlan::Target> outputs, const RasterPassPlan::Target& depth, radray::RDGTextureHandle& hierarchy) {
    using radray::gpu::BufferUse;
    const auto& terrain = *draws.Input.Frame.terrain;
    if (!(terrain.stage_mask & (1u << Solid)) || terrain.view_index >= draws.Input.Views.size()) return true;
    const auto& view = draws.Input.Views[terrain.view_index];
    // A sparse view costs less to draw than to split. Transformed compatibility
    // pipelines and sub-viewports do not have the same projection contract.
    if (!view.UseIndirect || !view.Draws || !view.Capabilities || !view.Capabilities->Features.IndirectFirstInstance ||
        !view.IndirectLimit || view.Draws->TotalIndirectArguments < 128 || !view.Draws->Layers[Solid].OcclusionExtent) return true;
    for (uint32_t stage = Solid; stage <= OitAccumulate; ++stage) {
        if (!(terrain.stage_mask & (1u << stage))) continue;
        const auto& viewport = terrain.viewports[stage];
        if (viewport.x || viewport.y || (viewport.width && (viewport.width != draws.Input.Frame.area.width || viewport.height != draws.Input.Frame.area.height))) return true;
    }
    const auto& layers = view.Draws->Layers;
    const auto& solids = layers[Solid].IndexedArguments;
    if (solids.empty()) return true;
    auto& memory = *draws.Input.Memory;
    const auto& camera = *draws.Shared.View;
    auto nearDraws = FrameArray<radray::gpu::DrawIndexedIndirectArguments>(memory, solids.size());
    bool occluders = false;
    for (size_t i = 0; i < solids.size(); ++i) {
        const auto& arg = solids[i];
        const auto& origin = view.Frame.Instances[arg.FirstInstance].origin;
        float distance2 = 0;
        for (uint32_t j = 0; j < 3; ++j) {
            const float offset = float(int64_t(origin[j]) - camera.camera_block[j]) + 8.f - camera.camera_fraction[j];
            distance2 += offset * offset;
        }
        // Split the opaque work, never duplicate it. Nearby surfaces supply an
        // exact post-POM depth test for the remaining sections of this frame.
        if (distance2 <= 64.f * 64.f || arg.InstanceCount > 1) {
            nearDraws[i] = arg;
            occluders = true;
        } else {
            nearDraws[i] = {};
        }
    }
    if (!occluders) return true;
    auto& graph = draws.Graph;
    const auto bytes = std::as_bytes(nearDraws);
    draws.TerrainArguments[Solid] = graph.CreateDynamicBuffer({.MaxSize = bytes.size(), .Usage = BufferUse::Indirect, .Residency = StreamResidency(bytes.size())},
                                                              radray::RDGUploadSource::BorrowedBytes(bytes));
    auto* nearPass = RasterPassPlan::Create(memory, draws.Input.Owner, draws.Area, outputs, &depth, true, "Urp.NearGeometry");
    if (!nearPass || !draws.Terrain(*nearPass, Solid, WorldDraws::TerrainOutput::Attributes)) return false;
    draws.Record(*nearPass);
    for (auto& target : outputs) target.Clear = 0;
    const auto* material = library.Builtin("luciora:urp_lighting");
    const auto* reduce = material->Find("luciora:occluders", 0);
    const auto* cull = material->Find("luciora:occlusion", 0);
    if (!reduce || !cull) return false;
    hierarchy = UrpVisibility::ReduceDepth(library, *reduce, graph, depth.Local->Handle, 8);
    if (!hierarchy.IsValid()) return false;
    const auto globals = draws.Imports.WorldViewBuffer(draws.Width, draws.Height);
    for (uint32_t layer = Solid; layer <= Translucent; ++layer) {
        const auto& args = layers[layer].IndexedArguments;
        const auto extent = layers[layer].OcclusionExtent;
        if (args.empty() || !extent) continue;
        if (layer == Translucent) {
            const auto stage = terrain.stage_mask & (1u << Translucent) ? Translucent : OitBounds;
            const auto* pipeline = terrain.stages[stage].pipeline;
            if (!pipeline || !pipeline->Impl->SelectWaterCoverage()) continue;
        }
        auto candidates = FrameArray<UrpVisibility::Candidate>(memory, args.size());
        for (size_t i = 0; i < args.size(); ++i) {
            const auto& arg = args[i];
            const auto& origin = view.Frame.Instances[arg.FirstInstance].origin;
            candidates[i] = {arg, {origin[0], origin[1], origin[2]}};
            if (layer == Solid && nearDraws[i].IndexCount) candidates[i].Draw.IndexCount = 0;
        }
        auto& output = draws.TerrainArguments[layer];
        output = graph.CreateBuffer({.Size = layers[layer].IndirectSize, .Usage = BufferUse::UnorderedAccess | BufferUse::Indirect});
        // The extra block encloses both anchored waves and plant deformation.
        if (!UrpVisibility::Cull(library, *cull, graph, globals, hierarchy, candidates, extent + 1.f, output)) return false;
    }
    return true;
}
}  // namespace

bool UrpVisibility::Cull(SrpShaderLibrary& library, const SrpMaterialPass& program, radray::RDGBuilder& graph, radray::RDGBufferHandle view, radray::RDGTextureHandle depth,
                         std::span<const Candidate> draws, float extent, radray::RDGBufferHandle output) {
    const auto bytes = std::as_bytes(draws);
    const auto input = graph.CreateDynamicBuffer({.MaxSize = bytes.size(), .Usage = radray::gpu::BufferUse::Resource, .Alignment = sizeof(Candidate), .Residency = StreamResidency(bytes.size())},
                                                 radray::RDGUploadSource::BorrowedBytes(bytes));
    const radray::array bindings{
        KernelPass::Binding{.Name = "PerView", .Buffer = view},
        KernelPass::Binding{.Name = "Occluders", .Texture = depth},
        KernelPass::Binding{.Name = "Draws", .Buffer = input, .Stride = sizeof(Candidate)},
        KernelPass::Binding{.Name = "Arguments", .Buffer = output, .Stride = sizeof(uint32_t)}};
    struct Params {
        uint32_t Count;
        float Extent;
        uint32_t Padding[2];
    };
    const Params params{uint32_t(draws.size()), extent, {}};
    auto pass = KernelPass::Create(library, program, 0, bindings, std::as_bytes(std::span{&params, 1}));
    const uint32_t groups = (params.Count + 63) / 64;
    return pass && std::move(*pass).AddCompute(graph, "Urp.Occlusion", {std::min(groups, 65535u), (groups + 65534) / 65535u, 1});
}

std::optional<UrpVisibility> UrpVisibility::RecordTerrain(SrpShaderLibrary& library, WorldDraws& draws, RasterPassPlan::Target color, const RasterPassPlan::Target& depth, bool occlusion) {
    using radray::gpu::TextureFormat;
    using radray::gpu::TextureUse;
    const auto attribute = [&](TextureFormat format) {
        return RasterPassPlan::Target{.Clear = 1, .Local = draws.Local(format, TextureUse::RenderTarget | TextureUse::Resource)};
    };
    const bool wind = (draws.Imports.Scene.ViewEffects & WorldLightingBindings::WindMotion) != 0;
    const auto surface = wind ? TextureFormat::RGBA16_FLOAT : TextureFormat::RG16_FLOAT;
    radray::array outputs{color, attribute(TextureFormat::RGBA8_UNORM), attribute(TextureFormat::RGBA8_UNORM), attribute(surface)};
    UrpVisibility result{};
    if (occlusion && !CullTerrain(library, draws, outputs, depth, result.Occluders)) return {};
    auto* opaque = RasterPassPlan::Create(*draws.Input.Memory, draws.Input.Owner, draws.Area, outputs, &depth, true, "Urp.Geometry");
    if (!opaque || !draws.Terrain(*opaque, Solid, WorldDraws::TerrainOutput::Attributes) || !draws.Terrain(*opaque, Cutout, WorldDraws::TerrainOutput::Attributes)) return {};
    draws.Record(*opaque);
    result.Shading = outputs[1].Local->Handle;
    result.BaseReflectance = outputs[2].Local->Handle;
    result.Distance = outputs[3].Local->Handle;
    return result;
}

radray::RDGTextureHandle UrpVisibility::ReduceDepth(SrpShaderLibrary& library, const SrpMaterialPass& program, radray::RDGBuilder& graph, radray::RDGTextureHandle depth, uint32_t divisor, bool baseOnly) {
    using radray::gpu::TextureUse;
    using radray::gpu::TextureAspect;
    using radray::gpu::TextureDimension;
    const auto descriptor = graph.GetTextureDescriptor(depth);
    if (!descriptor || !divisor) return {};
    const auto width = (descriptor->Width + divisor - 1) / divisor;
    const auto height = (descriptor->Height + divisor - 1) / divisor;
    const auto count = baseOnly ? 1u : uint32_t(std::bit_width(std::max(width, height)));
    const auto hierarchy = graph.CreateTexture({.Dim = TextureDimension::Dim2D, .Width = width, .Height = height, .DepthOrArraySize = 1, .MipLevels = count, .SampleCount = 1, .Format = radray::gpu::TextureFormat::R32_FLOAT, .Usage = TextureUse::Resource | TextureUse::UnorderedAccess | TextureUse::CopySource});
    for (uint32_t level = 0; level < count; ++level) {
        // Each dispatch sees just the preceding mip. SRV and UAV never cover the same subresource.
        const auto source = KernelPass::Binding{.Name = "DepthSource", .Texture = level ? hierarchy : depth, .View = {.Dim = TextureDimension::Dim2D, .Range = {.ArrayLayerCount = 1, .BaseMipLevel = level ? level - 1 : 0, .MipLevelCount = 1, .Aspects = level ? TextureAspect::Color : TextureAspect::Depth}}};
        const auto output = KernelPass::Binding{.Name = "DepthResult", .Texture = hierarchy, .View = {.Dim = TextureDimension::Dim2D, .Range = {.ArrayLayerCount = 1, .BaseMipLevel = level, .MipLevelCount = 1, .Aspects = TextureAspect::Color}}};
        const radray::array bindings{source, output};
        auto pass = KernelPass::Create(library, program, 0, bindings);
        const auto groups = [level](uint32_t size) { return (std::max(1u, size >> level) + 7u) / 8u; };
        if (!pass || !std::move(*pass).AddCompute(graph, divisor == 1 ? "Urp.HiZ" : baseOnly ? "Urp.FogDepth" : "Urp.Occluders", {groups(width), groups(height), 1u})) return {};
    }
    return hierarchy;
}
}  // namespace luciora
