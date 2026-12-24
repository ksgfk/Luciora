#include <luciora/tape/output_pass.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <utility>

#include <radray/logger.h>
#include <luciora/graph/frame_upload.h>
#include <luciora/pipeline/kernel_pass.h>
#include <luciora/pipeline/luisa_pass.h>
#include <luciora/shader/builtin_output_shaders.h>
#include <luciora/shader/luisa_program.h>
#include <luciora/shader/rhi_pipeline_library.h>

namespace luciora {
bool OutputPassResources::Accepts(const RhiProgramData& family, bool requireScaling) {
    bool scene = false, parameters = false;
    for (auto& group : family.SharedLayout.Groups)
        for (auto& entry : group.Bindings) {
            if (entry.Binding.Count != 1) return false;
            if (entry.Name == "SceneColor" && entry.Binding.Kind == radray::gpu::BindingKind::Texture) scene = true;
            if (entry.Name == "OutputParameters" && entry.Binding.Kind == radray::gpu::BindingKind::CBuffer &&
                entry.BufferByteSize >= (requireScaling ? 32u : 16u)) {
                parameters = true;
            }
        }
    return scene && parameters && family.Interface.VertexInputs.empty() &&
           family.Interface.ActiveBindings.size() == 2 && family.Interface.ActivePushConstants.empty();
}

namespace {
enum class DisplayEncoding : uint32_t {
    Sdr = 0,
    ScRgb = 1,
    Hdr10 = 2,
};

struct DisplayTransfer {
    bool LinearSource{};
    DisplayEncoding Encoding{};
    float PaperScale{1}, UiScale{1};
    radray::RDGTextureHandle Ui;
};

struct ExternalOutputKernel {
    RhiPipelineLibrary& Library;
    const SrpMaterialPass& Material;
    uint32_t Variant;
    const RhiPipelineLibrary::FullscreenPass& Layout;
};

ExternalOutputKernel ResolveExternalOutput(RhiPipelineLibrary& library, const SrpMaterialPass& pass, radray::gpu::TextureFormat format) {
    const auto variant = pass.FindVariant("Default");
    const auto* cached = variant ? library.Fullscreen(pass, *variant, format) : nullptr;
    if (!cached || !cached->OutputGroup) RADRAY_ABORT("Invalid fullscreen external output pipeline");
    return {library, pass, *variant, *cached};
}

void DrawExternalOutput(radray::RDGBuilder& graph, const ExternalOutputKernel& pass,
                        radray::RDGTextureHandle source, radray::RDGTextureHandle destination,
                        uint32_t width, uint32_t height, uint32_t sourceMip, bool flip, bool sizes) {
    const auto target = *graph.GetTextureDescriptor(destination);
    const radray::array<uint32_t, 12> words{
        flip ? target.Height : 0u,
        0u,
        0u,
        std::bit_cast<uint32_t>(1.0f),
        sizes ? width : 0u,
        sizes ? height : 0u,
        sizes ? target.Width : 0u,
        sizes ? target.Height : 0u,
        std::bit_cast<uint32_t>(1.0f),
        0u,
        0u,
        0u};
    const auto alignment = pass.Layout.UniformAlignment;
    const auto bytes = std::max<uint64_t>(sizeof(words), pass.Layout.OutputBytes);
    const auto size = bytes + (alignment - bytes % alignment) % alignment;
    const auto constants = graph.CreateDynamicBuffer(
        {.MaxSize = size, .Usage = radray::gpu::BufferUse::CBuffer},
        radray::RDGUploadSource::Generated(
            size,
            words,
            +[](const radray::array<uint32_t, 12>& constants, radray::RDGUploadWriteContext& ctx) noexcept {
                std::fill(ctx.Bytes.begin() + sizeof(constants), ctx.Bytes.end(), radray::byte{});
                std::memcpy(ctx.Bytes.data(), constants.data(), sizeof(constants));
                return true;
            }));
    const radray::array inputs{
        KernelPass::Binding{
            .Name = "SceneColor",
            .Texture = source,
            .View = {.Dim = radray::gpu::TextureDimension::Dim2D,
                     .Range = {0, 1, sourceMip, 1, radray::gpu::TextureAspect::Color}}},
        KernelPass::Binding{.Name = "OutputParameters", .Buffer = constants}};
    auto kernel = KernelPass::Create(pass.Library, pass.Material, pass.Variant, inputs);
    const KernelPass::Target color{.Texture = destination, .Load = radray::gpu::LoadAction::DontCare};
    if (!kernel || !std::move(*kernel).AddFullscreenRaster(graph, "Output.Present", {0, 0, target.Width, target.Height}, {&color, 1})) {
        RADRAY_ABORT("Cannot record external output kernel");
    }
}

bool DrawLuisaOutput(radray::RDGBuilder& graph,
                     LuisaShaderRuntime& luisa,
                     radray::RDGTextureHandle source,
                     radray::RDGTextureHandle destination,
                     uint32_t width,
                     uint32_t height,
                     uint32_t sourceMip,
                     bool flip,
                     bool sizes,
                     DisplayTransfer transfer = {}) {
    const auto target = *graph.GetTextureDescriptor(destination);
    compiler::OutputParameters params{};
    params.FlipHeight = flip ? static_cast<int32_t>(target.Height) : 0;
    params.LinearSource = transfer.LinearSource ? 1 : 0;
    params.Encoding = static_cast<int32_t>(transfer.Encoding);
    params.PaperScale = transfer.PaperScale;
    params.SrcWidth = sizes ? static_cast<int32_t>(width) : 0;
    params.SrcHeight = sizes ? static_cast<int32_t>(height) : 0;
    params.DstWidth = sizes ? static_cast<int32_t>(target.Width) : 0;
    params.DstHeight = sizes ? static_cast<int32_t>(target.Height) : 0;
    params.UiScale = transfer.UiScale;

    const LuisaTextureInput sceneInput{
        .Texture = source,
        .View = {.Dim = radray::gpu::TextureDimension::Dim2D,
                 .Range = {0, 1, sourceMip, 1, radray::gpu::TextureAspect::Color},
                 .Usage = radray::gpu::TextureViewUsage::Resource}};
    const LuisaTarget color{.Texture = destination, .Load = radray::gpu::LoadAction::DontCare};
    const radray::Rect area{0, 0, target.Width, target.Height};

    if (transfer.Ui.IsValid()) {
        auto program = luisa.Acquire(compiler::LayeredHdrOutputShaderDesc());
        if (!program) return false;
        const LuisaTextureInput uiInput{.Texture = transfer.Ui};
        return AddLuisaFullscreenPass(graph, "Output.Present", BindLuisaArgs(program, params, sceneInput, uiInput),
                                      area, {&color, 1});
    }
    auto program = luisa.Acquire(compiler::ImmediateOutputShaderDesc());
    if (!program) return false;
    return AddLuisaFullscreenPass(graph, "Output.Present", BindLuisaArgs(program, params, sceneInput),
                                  area, {&color, 1});
}
}  // namespace

bool OutputPassResources::TransferCanvas(radray::RDGBuilder& graph, LuisaShaderRuntime& luisa,
                                         radray::RDGTextureHandle source, radray::RDGTextureHandle destination,
                                         bool linearSource) {
    const auto target = *graph.GetTextureDescriptor(destination);
    return DrawLuisaOutput(
        graph, luisa, source, destination, target.Width, target.Height, 0, false, true,
        {.LinearSource = linearSource,
         .Encoding = linearSource ? DisplayEncoding::Sdr : DisplayEncoding::ScRgb,
         .Ui = {}});
}

bool OutputPassResources::CompositeUi(radray::RDGBuilder& graph, LuisaShaderRuntime& luisa,
                                      radray::RDGTextureHandle mirror, radray::RDGTextureHandle ui,
                                      radray::RDGTextureHandle& display, bool hdr) {
    const auto target = *graph.GetTextureDescriptor(mirror);
    // An SDR post chain may have replaced the scene. Preserve its result before adding GUI to the screenshot mirror.
    if (hdr && !display.IsValid()) {
        auto desc = target;
        desc.Format = radray::gpu::TextureFormat::RGBA16_FLOAT;
        desc.Usage = radray::gpu::TextureUse::RenderTarget | radray::gpu::TextureUse::Resource;
        display = graph.CreateTexture(desc);
        if (!DrawLuisaOutput(graph, luisa, mirror, display, target.Width, target.Height, 0, false, true,
                             {.Encoding = DisplayEncoding::ScRgb, .Ui = {}})) {
            return false;
        }
    }
    auto program = luisa.Acquire(compiler::UiMirrorShaderDesc());
    if (!program) return false;
    const LuisaTextureInput uiInput{.Texture = ui};
    using radray::gpu::BlendFactor;
    using radray::gpu::BlendOperation;
    const LuisaTarget color{
        .Texture = mirror,
        .Load = radray::gpu::LoadAction::Load,
        .Store = radray::gpu::StoreAction::Store,
        .Blend = radray::gpu::BlendState{
            {BlendFactor::One, BlendFactor::OneMinusSrcAlpha, BlendOperation::Add},
            {BlendFactor::One, BlendFactor::OneMinusSrcAlpha, BlendOperation::Add}}};
    return AddLuisaFullscreenPass(
        graph, "Output.UiMirror", BindLuisaArgs(program, uiInput),
        {0, 0, target.Width, target.Height}, {&color, 1});
}

void OutputPassResources::AddPass(
    radray::RDGBuilder& graph,
    RhiPipelineLibrary& shaders,
    LuisaShaderRuntime& luisa,
    radray::RDGTextureHandle source,
    radray::RDGTextureHandle destination,
    uint32_t width,
    uint32_t height,
    uint32_t sourceMip,
    bool flip,
    radray::gpu::SwapChainFormat format,
    HdrPresentationParams params,
    radray::RDGTextureHandle world,
    radray::RDGTextureHandle ui) {
    const auto* customPass = shaders.Find("luciora:output", "luciora:immediate");
    const auto target = *graph.GetTextureDescriptor(destination);
    using radray::gpu::SwapChainFormat;
    using radray::gpu::TextureFormat;
    const bool layered = world.IsValid() && format != SwapChainFormat::BT709_G22_8BIT;
    auto encoding = DisplayEncoding::Sdr;
    if (format == SwapChainFormat::BT709_G10_16BIT) encoding = DisplayEncoding::ScRgb;
    if (format == SwapChainFormat::BT2020_G2084_10BIT) encoding = DisplayEncoding::Hdr10;
    DisplayTransfer transfer{
        .LinearSource = layered,
        .Encoding = encoding,
        .PaperScale = layered ? params.PaperWhiteScale : params.UiWhiteScale,
        .UiScale = params.UiWhiteScale,
        .Ui = layered ? ui : radray::RDGTextureHandle{}};
    if (layered) {
        source = world;
        sourceMip = 0;
    }
    if (customPass) {
        const bool needsConversion = transfer.Encoding != DisplayEncoding::Sdr;
        const auto intermediateFormat = needsConversion ? TextureFormat::RGBA16_FLOAT : target.Format;
        if (layered) {
            // Supply the custom pack with display-encoded values, including highlights above one.
            auto composed = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D,
                                                 .Width = width,
                                                 .Height = height,
                                                 .DepthOrArraySize = 1,
                                                 .MipLevels = 1,
                                                 .SampleCount = 1,
                                                 .Format = intermediateFormat,
                                                 .Usage = radray::gpu::TextureUse::RenderTarget | radray::gpu::TextureUse::Resource});
            auto pre = transfer;
            pre.Encoding = DisplayEncoding::Sdr;
            pre.UiScale /= pre.PaperScale;
            pre.PaperScale = 1;
            if (!DrawLuisaOutput(graph, luisa, source, composed, width, height, 0, false, true, pre)) {
                RADRAY_ABORT("Cannot record built-in HDR pre-composition pass");
            }
            source = composed;
            transfer.LinearSource = false;
            transfer.Ui = {};
        }
        const auto custom = ResolveExternalOutput(shaders, *customPass, intermediateFormat);
        if (!needsConversion && (custom.Layout.OutputSizes || (width == target.Width && height == target.Height))) {
            DrawExternalOutput(graph, custom, source, destination, width, height, sourceMip, flip, custom.Layout.OutputSizes);
            return;
        }
        // Legacy packs operate on scene values. Apply display encoding once, after their pass.
        const auto outWidth = custom.Layout.OutputSizes ? target.Width : width;
        const auto outHeight = custom.Layout.OutputSizes ? target.Height : height;
        auto intermediate = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D,
                                                 .Width = outWidth,
                                                 .Height = outHeight,
                                                 .DepthOrArraySize = 1,
                                                 .MipLevels = 1,
                                                 .SampleCount = 1,
                                                 .Format = intermediateFormat,
                                                 .Usage = radray::gpu::TextureUse::RenderTarget | radray::gpu::TextureUse::Resource});
        DrawExternalOutput(graph, custom, source, intermediate, width, height, sourceMip, flip, custom.Layout.OutputSizes);
        width = outWidth;
        height = outHeight;
        source = intermediate;
        sourceMip = 0;
        flip = false;
    }
    if (!DrawLuisaOutput(graph, luisa, source, destination, width, height, sourceMip, flip, true, transfer)) {
        RADRAY_ABORT("Cannot record built-in Luisa output pass");
    }
}
}  // namespace luciora
