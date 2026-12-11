#include <luciora/pipeline/urp_world_renderer.h>

#include <algorithm>
#include <cmath>
#include <radray/logger.h>
#include <luciora/scene/world_color.h>

namespace luciora {
namespace {
constexpr auto kSceneFormat = radray::gpu::TextureFormat::RGBA16_FLOAT;
using radray::gpu::LoadAction;
using radray::gpu::TextureFormat;
using radray::gpu::TextureUse;

bool MirrorFormat(TextureFormat format) {
    return format == TextureFormat::RGBA8_UNORM || format == TextureFormat::BGRA8_UNORM;
}

radray::Rect Extent(radray::RDGBuilder& graph, const KernelPass::Target& target) {
    const auto& desc = *graph.GetTextureDescriptor(target.Texture);
    return {0, 0, std::max(1u, desc.Width >> target.Slice.MipLevel), std::max(1u, desc.Height >> target.Slice.MipLevel)};
}
}  // namespace

UrpTonemap::UrpTonemap(SrpShaderLibrary& library, const SrpMaterialPass& color, const SrpMaterialPass& depth,
                       radray::gpu::Sampler* linear, uint32_t copy, uint32_t decode, uint32_t encode, uint32_t dual)
    : _library(library), _color(color), _depth(depth), _linear(linear), _copy(copy), _decode(decode), _encode(encode), _dual(dual) {}

std::optional<UrpTonemap> UrpTonemap::Create(radray::gpu::Device& device, SrpShaderLibrary& library) {
    const auto* material = library.Builtin("luciora:urp_scene_color");
    if (!material) return {};
    const auto* color = material->Find("luciora:tonemap", 0);
    const auto* depth = material->Find("luciora:resolve_depth", 0);
    if (!color || !depth || !library.Layout(*depth, 0)) return {};
    const auto copy = color->FindVariant("TRANSFER=COPY");
    const auto decode = color->FindVariant("TRANSFER=DECODE");
    const auto encode = color->FindVariant("TRANSFER=ENCODE");
    const auto dual = color->FindVariant("TRANSFER=DUAL");
    auto* sampler = GetTextureSampler(device, 28, {0, 1, 0.f, 1});
    if (!copy || !decode || !encode || !dual || !sampler) return {};
    for (auto variant : {*copy, *decode, *encode, *dual})
        if (!library.Layout(*color, variant)) return {};
    return UrpTonemap(library, *color, *depth, sampler, *copy, *decode, *encode, *dual);
}

bool UrpTonemap::Color(radray::RDGBuilder& graph, radray::Rect area, const KernelPass::Target& source, const KernelPass::Target& destination,
                       const RendererConfig& config, bool load, radray::RDGTextureHandle display, float headroom) const {
    const auto target = Extent(graph, destination);
    const bool mirror = MirrorFormat(graph.GetTextureDescriptor(load ? source.Texture : destination.Texture)->Format);
    const auto variant = display.IsValid() ? _dual : !mirror ? _copy
                                                 : load      ? _decode
                                                             : _encode;
    struct Constants {
        float InvWidth, InvHeight, Exposure, Headroom;
        uint32_t Operator, Padding[3];
    };
    const Constants values{1.f / float(target.Width), 1.f / float(target.Height), std::exp2(config.ExposureEv), headroom, uint32_t(config.Tonemap), {}};
    const radray::array bindings{
        KernelPass::Binding{.Name = "SceneColor", .Texture = source.Texture, .View = {.Dim = radray::gpu::TextureDimension::Dim2DArray, .Range = source.Slice.ToSubresourceRange(radray::gpu::TextureAspect::Color)}},
        KernelPass::Binding{.Name = "LinearClampSampler", .Sampler = _linear}};
    auto pass = KernelPass::Create(_library, _color, variant, bindings, std::as_bytes(std::span{&values, 1}));
    const radray::array outputs{destination, KernelPass::Target{.Texture = display, .Load = LoadAction::DontCare}};
    return pass && std::move(*pass).AddFullscreenRaster(graph, load ? "Urp.LoadColor" : "Urp.Tonemap", area, {outputs.data(), display.IsValid() ? 2u : 1u});
}

bool UrpTonemap::Depth(radray::RDGBuilder& graph, radray::Rect area, const KernelPass::Target& source, const KernelPass::Target& destination, bool load) const {
    const auto src = Extent(graph, source);
    const auto dst = Extent(graph, destination);
    const radray::array values{float(src.Width) / float(dst.Width), float(src.Height) / float(dst.Height), float(src.Width - 1), float(src.Height - 1)};
    const KernelPass::Binding depth{.Name = "SceneDepth", .Texture = source.Texture, .View = {.Dim = radray::gpu::TextureDimension::Dim2DArray, .Range = source.Slice.ToSubresourceRange(radray::gpu::TextureAspect::Depth)}};
    auto pass = KernelPass::Create(_library, _depth, 0, {&depth, 1}, std::as_bytes(std::span{values}));
    return pass && std::move(*pass).AddFullscreenRaster(graph, load ? "Urp.LoadDepth" : "Urp.ResolveDepth", area, {}, &destination);
}

UrpWorldRenderer::UrpWorldRenderer(Resources resources, const RendererConfig& config, UrpTonemap transfer)
    : WorldRenderer(std::move(resources), config), _transfer(transfer) {}

radray::unique_ptr<UrpWorldRenderer> UrpWorldRenderer::Create(radray::DeviceContext& device, SrpShaderLibrary& session, const RendererConfig& config) {
    auto resources = Resources::Create(device, session, true);
    if (!resources) return {};
    auto transfer = UrpTonemap::Create(device.GetDevice(), *resources->Library);
    if (!transfer) {
        RADRAY_ERR_LOG("Missing URP color or depth transfer kernel");
        return {};
    }
    const auto* linearMesh = resources->Mesh.get();
    if (!linearMesh) return {};
    const auto depth = radray::gpu::TextureFormat::D32_FLOAT;
    const std::span colors{&kSceneFormat, 1};
    for (uint32_t stage = Solid; stage <= Translucent; ++stage) {
        if (!linearMesh->Pipeline(stage, false, false, colors, depth) ||
            (stage <= Cutout && !linearMesh->Pipeline(stage, false, true, colors, depth))) return {};
    }
    if (linearMesh->SupportsWireframe() && (!linearMesh->Pipeline(Solid, true, false, colors, depth) ||
                                            !linearMesh->Pipeline(Solid, true, true, colors, depth))) return {};
    return radray::unique_ptr<UrpWorldRenderer>(new UrpWorldRenderer(std::move(*resources), config, *transfer));
}

std::string_view UrpWorldRenderer::Id() const noexcept { return "luciora:urp"; }
bool UrpWorldRenderer::SupportsHdrScene() const noexcept { return true; }

bool UrpWorldRenderer::RecordWorld(radray::RDGBuilder& graph, FrameTextureImports& imports, const CompiledWorldInput& input,
                                   WorldGraphResources& resources) {
    const auto& frame = input.Frame;
    const auto& config = Config();
    const auto* output = ResolveHandle(input.Owner, frame.color.texture);
    const auto* depth = ResolveHandle(input.Owner, frame.depth.texture);
    if (!output || !depth) return false;
    const auto outWidth = std::max(1u, output->Desc.Width >> frame.color.mip);
    const auto outHeight = std::max(1u, output->Desc.Height >> frame.color.mip);
    if (outWidth != std::max(1u, depth->Desc.Width >> frame.depth.mip) || outHeight != std::max(1u, depth->Desc.Height >> frame.depth.mip)) return false;
    const auto scaled = [&](uint32_t size) { return std::max(1u, uint32_t(std::lround(double(size) * config.RenderScale))); };
    const auto width = scaled(outWidth), height = scaled(outHeight);
    const auto rect = WorldDraws::ScaleRect(frame.area, outWidth, outHeight, width, height);
    if (!rect.width || !rect.height) return true;
    const radray::Rect renderArea{rect.x, rect.y, rect.width, rect.height};
    const radray::Rect outputArea{frame.area.x, frame.area.y, frame.area.width, frame.area.height};
    const bool full = outputArea.Width == outWidth && outputArea.Height == outHeight;
    const bool clear = frame.flags & LC_WORLD_CLEAR;
    const bool primary = full && !frame.color.mip && !frame.color.layer;
    const bool continued = primary && !clear && resources.Output.Mirror == output && resources.Output.Scene.IsValid();
    auto external = [&](const lc_world_target& view, bool discard) {
        const bool single = view.texture->Desc.MipLevels == 1 && view.texture->Desc.ArrayLayers == 1;
        return KernelPass::Target{.Texture = imports.Import(view.texture, discard && single && full),
                                  .Load = full ? LoadAction::DontCare : LoadAction::Load,
                                  .Slice = {view.mip, view.layer, 1}};
    };
    const auto mirror = external(frame.color, clear || continued);
    const auto mainDepth = external(frame.depth, clear);
    auto locals = FrameArray<RasterPassPlan::LocalColor>(*input.Memory, 2);
    auto& color = locals[0];
    auto& sceneDepth = locals[1];
    color.Descriptor = {.Dim = radray::gpu::TextureDimension::Dim2D, .Width = width, .Height = height, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = kSceneFormat, .Usage = TextureUse::RenderTarget | TextureUse::Resource};
    color.Handle = continued ? resources.Output.Scene : graph.CreateTexture(color.Descriptor);
    sceneDepth.Descriptor = color.Descriptor;
    sceneDepth.Descriptor.Format = TextureFormat::D32_FLOAT;
    sceneDepth.Descriptor.Usage = TextureUse::DepthStencilWrite | TextureUse::DepthStencilRead | TextureUse::Resource;
    sceneDepth.Handle = graph.CreateTexture(sceneDepth.Descriptor);
    const KernelPass::Target scene{.Texture = color.Handle, .Load = LoadAction::DontCare};
    const KernelPass::Target z{.Texture = sceneDepth.Handle, .Load = LoadAction::DontCare};
    const radray::Rect extent{0, 0, width, height};
    // Partial passes need valid neighbors for the reconstruction filter.
    if ((!clear || !full) && !continued && !_transfer.Color(graph, extent, mirror, scene, config, true)) return false;
    if ((!clear || !full) && !_transfer.Depth(graph, extent, mainDepth, z, true)) return false;
    resources.View = frame.view;
    if (frame.view) {
        auto& view = FrameArray<lc_world_state>(*input.Memory, 1).front();
        view = *frame.view;
        DecodeWorldRgb(view.clear_color);
        DecodeWorldRgb(view.fog_color);
        DecodeWorldRgb(view.sky_color_flash);
        view.cloud_color = DecodeWorldArgb(view.cloud_color);
        view.border_tint = DecodeWorldArgb(view.border_tint);
        resources.View = &view;
    }
    if (!RecordGeometry(graph, imports, input, resources, {.Local = &color}, {.Local = &sceneDepth}, renderArea)) return false;
    radray::RDGTextureHandle display;
    if (primary && output == resources.Presented) {
        auto hdr = color.Descriptor;
        hdr.Width = outWidth;
        hdr.Height = outHeight;
        display = graph.CreateTexture(hdr);
    }
    if (!_transfer.Color(graph, outputArea, scene, mirror, config, false, display, resources.Headroom) ||
        !_transfer.Depth(graph, outputArea, z, mainDepth, false)) return false;
    graph.MarkOutput(mirror.Texture);
    graph.MarkOutput(mainDepth.Texture);
    if (primary)
        resources.Output = {output, color.Handle, display, {}};
    else
        resources.Output.Invalidate(output);
    return true;
}
}  // namespace luciora
