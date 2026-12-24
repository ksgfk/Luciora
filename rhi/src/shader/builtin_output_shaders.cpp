#include <luciora/shader/builtin_output_shaders.h>
#include <luciora/shader/dsl_rhi_intrinsics.h>
#include <array>

namespace luciora::compiler {
namespace {
struct ScreenVertexIn {
    uint32_t vertex_id;
    [[nodiscard]] static auto luisa_compute_member_attributes() noexcept {
        return std::array{SemanticAttribute("SV_VertexID")};
    }
};

struct ScreenFragIn {
    luisa::float4 position;
    [[nodiscard]] static auto luisa_compute_member_attributes() noexcept {
        return std::array{SemanticAttribute("SV_Position")};
    }
};
}  // namespace
}  // namespace luciora::compiler

LUISA_STRUCT(luciora::compiler::OutputParameters, FlipHeight, LinearSource, Encoding, PaperScale, SrcWidth, SrcHeight, DstWidth, DstHeight, UiScale, Pad) {};
LUISA_STRUCT(luciora::compiler::ScreenVertexIn, vertex_id) {};
LUISA_STRUCT(luciora::compiler::ScreenFragIn, position) {};

namespace luciora::compiler {
namespace {
Float Decode(Real channel) {
    auto x = lc::abs(channel);
    auto y = lc::select(lc::pow((x + 0.055f) / 1.055f, 2.4f), x / 12.92f, x <= 0.04045f);
    return lc::select(y, -y, channel < 0.f);
}

Float Encode(Real channel) {
    auto x = lc::abs(channel);
    auto y = lc::select(1.055f * lc::pow(x, 1.f / 2.4f) - 0.055f, x * 12.92f, x < 0.0031308f);
    return lc::select(y, -y, channel < 0.f);
}

Float4 OutputShade(const lc::Var<ScreenFragIn>& in, const lc::Var<lc::Image<float>>& scene,
                   const lc::Var<OutputParameters>& params, bool layers, const lc::Var<lc::Image<float>>& ui) {
    auto px = lc::cast<int32_t>(in.position.x);
    auto py = lc::cast<int32_t>(in.position.y);
    auto scale = [](lc::Expr<int32_t> p, lc::Expr<int32_t> src, lc::Expr<int32_t> dst) {
        auto scaled = lc::clamp((p * src) / lc::max(dst, 1), 0, src - 1);
        return lc::select(p, scaled, src > 0);
    };
    auto x = scale(px, params.SrcWidth, params.DstWidth);
    auto y = scale(py, params.SrcHeight, params.DstHeight);
    auto height = lc::select(params.FlipHeight, params.SrcHeight, params.SrcHeight > 0);
    y = lc::select(y, height - 1 - y, params.FlipHeight > 0);

    auto pixel = scene.read(lc::make_uint2(lc::cast<uint32_t>(x), lc::cast<uint32_t>(y)));
    auto bypass = (params.Encoding == 0) & (params.LinearSource == 0);
    std::array<Float, 3> src{pixel.x, pixel.y, pixel.z};
    std::array<Float, 3> light;
    Float coverage = 0.f;
    Float norm = 0.f;
    std::array<Float, 4> overlay{0.f, 0.f, 0.f, 0.f};
    if (layers) {
        auto top = ui.read(lc::make_uint2(lc::cast<uint32_t>(x), lc::cast<uint32_t>(y)));
        overlay = {top.x, top.y, top.z, top.w};
        coverage = overlay[3];
        norm = lc::max(lc::max(overlay[0], overlay[1]), lc::max(overlay[2], coverage));
    }
    for (uint32_t k = 0; k < 3; ++k) {
        light[k] = lc::select(Decode(src[k]), src[k], params.LinearSource != 0) * params.PaperScale;
        if (layers) {
            auto uiLinear = Decode(overlay[k] / lc::max(norm, 0.0001f)) * norm;
            light[k] = light[k] * (1.f - coverage) + lc::select(0.f, uiLinear, norm > 0.0001f) * params.UiScale;
        }
    }
    auto seed = lc::cast<uint32_t>(x) * 1664525u + lc::cast<uint32_t>(y) * 1013904223u;
    seed = (seed ^ (seed >> 16u)) * 2246822519u;
    auto dither = (lc::cast<float>(seed & 1023u) - lc::cast<float>((seed >> 16u) & 1023u)) / (1023.f * 1023.f);
    constexpr float kMatrix[][3] = {
        {0.627404f, 0.329283f, 0.043313f},
        {0.069097f, 0.919540f, 0.011362f},
        {0.016392f, 0.088013f, 0.895595f},
    };
    std::array<Float, 3> outRgb;
    for (uint32_t k = 0; k < 3; ++k) {
        auto c = light[0] * kMatrix[k][0] + light[1] * kMatrix[k][1] + light[2] * kMatrix[k][2];
        auto p = lc::pow(lc::saturate(c * 0.008f), 2610.f / 16384.f);
        auto pq = lc::pow((3424.f / 4096.f + (2413.f / 128.f) * p) / (1.f + (2392.f / 128.f) * p), 2523.f / 32.f);
        auto hdr = lc::select(lc::saturate(pq + dither), light[k], params.Encoding == 1);
        outRgb[k] = lc::select(lc::select(hdr, Encode(light[k]), params.Encoding == 0), src[k], bypass);
    }
    return lc::make_float4(outRgb[0], outRgb[1], outRgb[2], lc::select(1.f, pixel.w, bypass));
}
}  // namespace

void AddOutputShaders(std::vector<Builtin>& result, bool d3d) {
    lc::RasterStageKernel<luisa::float4(ScreenVertexIn)> screenVs = [](lc::Var<ScreenVertexIn> in) {
        return lc::make_float4(lc::select(-1.f, 3.f, in.vertex_id == 1u), lc::select(-1.f, 3.f, in.vertex_id == 2u), 0.f, 1.f);
    };
    auto vs = CompileRaster({.Pixel = false, .PreciseMath = true, .HasStageInput = true, .Bindings = {}, .ExtraResources = {}}, d3d, screenVs);

    lc::RasterStageKernel<luisa::float4(ScreenFragIn, lc::Image<float>, lc::Image<float>, lc::Image<float>,
                                         lc::Image<float>, lc::Image<float>, lc::ByteBuffer, lc::Image<uint32_t>)>
        worldCanvas = [](lc::Var<ScreenFragIn> in, const lc::Var<lc::Image<float>>& scene,
                         const lc::Var<lc::Image<float>>&, const lc::Var<lc::Image<float>>&,
                         const lc::Var<lc::Image<float>>&, const lc::Var<lc::Image<float>>&,
                         const lc::Var<lc::ByteBuffer>&, const lc::Var<lc::Image<uint32_t>>&) {
            auto pixel = scene.read(lc::make_uint2(lc::cast<uint32_t>(in.position.x), lc::cast<uint32_t>(in.position.y)));
            return lc::make_float4(Decode(pixel.x), Decode(pixel.y), Decode(pixel.z), 1.f);
        };
    NativeStageSpec canvasSpec{
        .Pixel = true,
        .Bindings = {
            {2, 0, "SceneColor"},
            {2, 1, "BlockAtlas"},
            {2, 2, "Lightmap"},
            {2, 3, "NormalAtlas"},
            {2, 4, "SpecularAtlas"},
            {2, 5, "Materials"},
            {2, 6, "MaterialLut"},
        },
        .ExtraResources = {},
    };
    result.push_back({"luciora:output", "luciora:world_canvas", vs, CompileRaster(canvasSpec, d3d, worldCanvas)});

    lc::RasterStageKernel<luisa::float4(ScreenFragIn, lc::Image<float>, OutputParameters)> immediatePs =
        [](lc::Var<ScreenFragIn> in, const lc::Var<lc::Image<float>>& scene, lc::Var<OutputParameters> params) {
            return OutputShade(in, scene, params, false, scene);
        };
    NativeStageSpec immediateSpec{
        .Pixel = true,
        .Bindings = {
            {2, 0, "SceneColor"},
            {2, 1, "OutputParameters"},
        },
        .ExtraResources = {},
    };
    result.push_back({"luciora:output", "luciora:immediate", vs, CompileRaster(immediateSpec, d3d, immediatePs)});

    lc::RasterStageKernel<luisa::float4(ScreenFragIn, lc::Image<float>, OutputParameters, lc::Image<float>)> layeredPs =
        [](lc::Var<ScreenFragIn> in, const lc::Var<lc::Image<float>>& scene, lc::Var<OutputParameters> params, const lc::Var<lc::Image<float>>& ui) {
            return OutputShade(in, scene, params, true, ui);
        };
    NativeStageSpec layeredSpec{
        .Pixel = true,
        .Bindings = {
            {2, 0, "SceneColor"},
            {2, 1, "OutputParameters"},
            {2, 2, "UiLayer"},
        },
        .ExtraResources = {},
    };
    result.push_back({"luciora:output", "luciora:hdr_layers", vs, CompileRaster(layeredSpec, d3d, layeredPs)});

    lc::RasterStageKernel<luisa::float4(ScreenFragIn, lc::Image<float>)> mirrorPs =
        [](lc::Var<ScreenFragIn> in, const lc::Var<lc::Image<float>>& ui) {
            return ui.read(lc::make_uint2(lc::cast<uint32_t>(in.position.x), lc::cast<uint32_t>(in.position.y)));
        };
    NativeStageSpec mirrorSpec{
        .Pixel = true,
        .Bindings = {
            {2, 0, "UiLayer"},
        },
        .ExtraResources = {},
    };
    result.push_back({"luciora:output", "luciora:ui_mirror", vs, CompileRaster(mirrorSpec, d3d, mirrorPs)});
}
}  // namespace luciora::compiler
