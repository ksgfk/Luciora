#include <luciora/tape/output_pass.h>

#include <radray/logger.h>
#include <luciora/pipeline/luisa_pass.h>
#include <luciora/shader/builtin_output_shaders.h>
#include <luciora/shader/luisa_program.h>

namespace luciora {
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
    using radray::gpu::SwapChainFormat;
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
    if (!DrawLuisaOutput(graph, luisa, source, destination, width, height, sourceMip, flip, true, transfer)) {
        RADRAY_ABORT("Cannot record built-in Luisa output pass");
    }
}
}  // namespace luciora
