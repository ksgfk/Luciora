#include <luciora/tape/output_pass.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <utility>

#include <radray/logger.h>
#include <radray/inline_vector.h>
#include <luciora/graph/frame_upload.h>
#include <luciora/pipeline/kernel_pass.h>
#include <luciora/shader/rhi_pipeline_library.h>

namespace luciora {
bool OutputPassResources::Accepts(const RhiProgramData& family, bool requireScaling) {
    bool scene = false, parameters = false;
    for (auto& group : family.SharedLayout.Groups)
        for (auto& entry : group.Bindings) {
            if (entry.Binding.Count != 1) return false;
            if (entry.Name == "SceneColor" && entry.Binding.Kind == radray::gpu::BindingKind::Texture) scene = true;
            if (entry.Name == "OutputParameters" && entry.Binding.Kind == radray::gpu::BindingKind::CBuffer && entry.BufferByteSize >= (requireScaling ? 32u : 16u)) parameters = true;
        }
    return scene && parameters && family.Interface.VertexInputs.empty() && family.Interface.ActiveBindings.size() == 2 && family.Interface.ActivePushConstants.empty();
}

namespace {
enum class DisplayEncoding : uint32_t { Sdr,
                                        ScRgb,
                                        Hdr10 };

struct DisplayTransfer {
    bool LinearSource{};
    DisplayEncoding Encoding{};
    float PaperScale{1}, UiScale{1};
    radray::RDGTextureHandle Ui;
};

struct OutputKernel {
    RhiPipelineLibrary& Library;
    const SrpMaterialPass& Material;
    uint32_t Variant;
    const RhiPipelineLibrary::FullscreenPass& Layout;
};

OutputKernel ResolveOutput(RhiPipelineLibrary& library, const SrpMaterialPass& pass, radray::gpu::TextureFormat format) {
    const auto variant = pass.FindVariant("Default");
    const auto* cached = variant ? library.Fullscreen(pass, *variant, format) : nullptr;
    if (!cached || !cached->OutputGroup) RADRAY_ABORT("Invalid fullscreen output pipeline");
    return {library, pass, *variant, *cached};
}

void DrawOutput(radray::RDGBuilder& graph, const OutputKernel& pass,
                radray::RDGTextureHandle source, radray::RDGTextureHandle destination, uint32_t width, uint32_t height,
                uint32_t sourceMip, bool flip, bool sizes, DisplayTransfer transfer = {}) {
    const auto target = *graph.GetTextureDescriptor(destination);
    const radray::array<uint32_t, 12> words{flip ? target.Height : 0, uint32_t(transfer.LinearSource), uint32_t(transfer.Encoding), std::bit_cast<uint32_t>(transfer.PaperScale),
                                            sizes ? width : 0, sizes ? height : 0, sizes ? target.Width : 0, sizes ? target.Height : 0, std::bit_cast<uint32_t>(transfer.UiScale)};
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
        KernelPass::Binding{.Name = "SceneColor", .Texture = source, .View = {.Dim = radray::gpu::TextureDimension::Dim2D, .Range = {0, 1, sourceMip, 1, radray::gpu::TextureAspect::Color}}},
        KernelPass::Binding{.Name = "OutputParameters", .Buffer = constants},
        KernelPass::Binding{.Name = "UiLayer", .Texture = transfer.Ui}};
    auto kernel = KernelPass::Create(pass.Library, pass.Material, pass.Variant, inputs);
    const KernelPass::Target color{.Texture = destination, .Load = radray::gpu::LoadAction::DontCare};
    if (!kernel || !std::move(*kernel).AddFullscreenRaster(graph, "Output.Present", {0, 0, target.Width, target.Height}, {&color, 1}))
        RADRAY_ABORT("Cannot record output kernel");
}
}  // namespace

bool OutputPassResources::TransferCanvas(radray::RDGBuilder& graph, RhiPipelineLibrary& shaders, radray::RDGTextureHandle source,
                                         radray::RDGTextureHandle destination, bool linearSource) {
    const auto* builtin = shaders.Builtin("luciora:output");
    const auto* transfer = builtin ? builtin->Find("luciora:immediate", 0) : nullptr;
    if (!transfer) return false;
    const auto target = *graph.GetTextureDescriptor(destination);
    DrawOutput(graph, ResolveOutput(shaders, *transfer, target.Format), source, destination, target.Width, target.Height,
               0, false, true, {.LinearSource = linearSource, .Encoding = linearSource ? DisplayEncoding::Sdr : DisplayEncoding::ScRgb, .Ui = {}});
    return true;
}

bool OutputPassResources::CompositeUi(radray::RDGBuilder& graph, RhiPipelineLibrary& shaders, radray::RDGTextureHandle mirror,
                                      radray::RDGTextureHandle ui, radray::RDGTextureHandle& display, bool hdr) {
    const auto* builtin = shaders.Builtin("luciora:output");
    const auto* material = builtin ? builtin->Find("luciora:ui_mirror", 0) : nullptr;
    const auto* transfer = builtin ? builtin->Find("luciora:immediate", 0) : nullptr;
    if (!material || !transfer) return false;
    const auto target = *graph.GetTextureDescriptor(mirror);
    // An SDR post chain may have replaced the scene. Preserve its result before adding GUI to the screenshot mirror.
    if (hdr && !display.IsValid()) {
        auto desc = target;
        desc.Format = radray::gpu::TextureFormat::RGBA16_FLOAT;
        desc.Usage = radray::gpu::TextureUse::RenderTarget | radray::gpu::TextureUse::Resource;
        display = graph.CreateTexture(desc);
        DrawOutput(graph, ResolveOutput(shaders, *transfer, desc.Format), mirror, display, target.Width, target.Height,
                   0, false, true, {.Encoding = DisplayEncoding::ScRgb, .Ui = {}});
    }
    const KernelPass::Binding texture{.Name = "UiLayer", .Texture = ui};
    const KernelPass::Target color{.Texture = mirror};
    auto kernel = KernelPass::Create(shaders, *material, 0, {&texture, 1});
    return kernel && std::move(*kernel).AddFullscreenRaster(graph, "Output.UiMirror", {0, 0, target.Width, target.Height}, {&color, 1});
}

void OutputPassResources::AddPass(
    radray::RDGBuilder& graph,
    RhiPipelineLibrary& shaders,
    radray::RDGTextureHandle source,
    radray::RDGTextureHandle destination,
    uint32_t width,
    uint32_t height,
    uint32_t sourceMip,
    bool flip, radray::gpu::SwapChainFormat format, HdrPresentationParams params,
    radray::RDGTextureHandle world, radray::RDGTextureHandle ui) {
    const auto* builtin = shaders.Builtin("luciora:output");
    const auto* fallback = builtin ? builtin->Find("luciora:immediate", 0) : nullptr;
    const auto* pass = shaders.Find("luciora:output", "luciora:immediate");
    if (!pass) pass = fallback;
    if (!fallback) RADRAY_ABORT("Missing built-in output shader");
    const auto target = *graph.GetTextureDescriptor(destination);
    using radray::gpu::TextureFormat;
    using radray::gpu::SwapChainFormat;
    const bool layered = world.IsValid() && format != SwapChainFormat::BT709_G22_8BIT;
    auto encoding = DisplayEncoding::Sdr;
    if (format == SwapChainFormat::BT709_G10_16BIT) encoding = DisplayEncoding::ScRgb;
    if (format == SwapChainFormat::BT2020_G2084_10BIT) encoding = DisplayEncoding::Hdr10;
    DisplayTransfer transfer{.LinearSource = layered,
                             .Encoding = encoding,
                             .PaperScale = layered ? params.PaperWhiteScale : params.UiWhiteScale,
                             .UiScale = params.UiWhiteScale,
                             .Ui = layered ? ui : radray::RDGTextureHandle{}};
    const auto* composite = transfer.Ui.IsValid() ? builtin->Find("luciora:hdr_layers", 0) : fallback;
    if (!composite) RADRAY_ABORT("Missing built-in HDR composition pass");
    if (layered) {
        source = world;
        sourceMip = 0;
    }
    if (pass != fallback) {
        const bool needsConversion = transfer.Encoding != DisplayEncoding::Sdr;
        const auto intermediateFormat = needsConversion ? TextureFormat::RGBA16_FLOAT : target.Format;
        if (layered) {
            // Supply the custom pack with display-encoded values, including highlights above one.
            auto composed = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = width, .Height = height, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = intermediateFormat, .Usage = radray::gpu::TextureUse::RenderTarget | radray::gpu::TextureUse::Resource});
            auto pre = transfer;
            pre.Encoding = DisplayEncoding::Sdr;
            pre.UiScale /= pre.PaperScale;
            pre.PaperScale = 1;
            DrawOutput(graph, ResolveOutput(shaders, *composite, intermediateFormat), source, composed, width, height, 0, false, true, pre);
            source = composed;
            transfer.LinearSource = false;
            transfer.Ui = {};
            composite = fallback;
        }
        const auto& custom = ResolveOutput(shaders, *pass, intermediateFormat);
        if (!needsConversion && (custom.Layout.OutputSizes || (width == target.Width && height == target.Height))) {
            DrawOutput(graph, custom, source, destination, width, height, sourceMip, flip, custom.Layout.OutputSizes);
            return;
        }
        // Legacy packs operate on scene values. Apply display encoding once, after their pass.
        const auto outWidth = custom.Layout.OutputSizes ? target.Width : width;
        const auto outHeight = custom.Layout.OutputSizes ? target.Height : height;
        auto intermediate = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = outWidth, .Height = outHeight, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = intermediateFormat, .Usage = radray::gpu::TextureUse::RenderTarget | radray::gpu::TextureUse::Resource});
        DrawOutput(graph, custom, source, intermediate, width, height, sourceMip, flip, custom.Layout.OutputSizes);
        width = outWidth;
        height = outHeight;
        source = intermediate;
        sourceMip = 0;
        flip = false;
    }
    const auto& output = ResolveOutput(shaders, *composite, target.Format);
    DrawOutput(graph, output, source, destination, width, height, sourceMip, flip, true, transfer);
}
}  // namespace luciora
