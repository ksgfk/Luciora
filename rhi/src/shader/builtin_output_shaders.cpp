#include <luciora/shader/builtin_output_shaders.h>

#include "luisa_dsl_compile.h"

#include <array>

namespace luciora::compiler {
namespace {

struct OutputScreenVertexIn {
    uint32_t VertexId;
    [[nodiscard]] static auto luisa_compute_member_attributes() noexcept {
        return std::array{luisa::compute::Attribute{"vertex_id", ""}};
    }
};

}  // namespace
}  // namespace luciora::compiler

LUISA_STRUCT(luciora::compiler::OutputParameters,
             FlipHeight, LinearSource, Encoding, PaperScale,
             SrcWidth, SrcHeight, DstWidth, DstHeight, UiScale, Pad){};
LUISA_STRUCT(luciora::compiler::OutputScreenVertexIn, VertexId){};

namespace luciora::compiler {
namespace {

namespace lc = luisa::compute;

lc::Float DecodeSrgb(lc::Expr<float> channel) {
    auto x = lc::abs(channel);
    auto y = lc::select(lc::pow((x + 0.055f) / 1.055f, 2.4f), x / 12.92f, x <= 0.04045f);
    return lc::select(y, -y, channel < 0.f);
}

lc::Float EncodeSrgb(lc::Expr<float> channel) {
    auto x = lc::abs(channel);
    auto y = lc::select(1.055f * lc::pow(x, 1.f / 2.4f) - 0.055f, x * 12.92f, x < 0.0031308f);
    return lc::select(y, -y, channel < 0.f);
}

lc::Float4 ShadeOutput(const lc::Var<luisa::float4>& fragPos,
                       const lc::Var<OutputParameters>& params,
                       const lc::ImageVar<float>& scene,
                       bool layers,
                       const lc::ImageVar<float>* ui) {
    auto px = lc::cast<int32_t>(fragPos.x);
    auto py = lc::cast<int32_t>(fragPos.y);
    auto scale = [](lc::Expr<int32_t> p, lc::Expr<int32_t> src, lc::Expr<int32_t> dst) {
        auto scaled = lc::clamp((p * src) / lc::max(dst, 1), 0, src - 1);
        return lc::select(p, scaled, src > 0);
    };
    auto x = scale(px, params.SrcWidth, params.DstWidth);
    auto y = scale(py, params.SrcHeight, params.DstHeight);
    auto height = lc::select(params.FlipHeight, params.SrcHeight, params.SrcHeight > 0);
    y = lc::select(y, height - 1 - y, params.FlipHeight > 0);

    auto coord = lc::make_uint2(lc::cast<uint32_t>(x), lc::cast<uint32_t>(y));
    auto pixel = scene.read(coord);
    auto bypass = (params.Encoding == 0) & (params.LinearSource == 0);
    std::array<lc::Float, 3> src{pixel.x, pixel.y, pixel.z};
    std::array<lc::Float, 3> light;
    lc::Float coverage = 0.f;
    lc::Float norm = 0.f;
    std::array<lc::Float, 4> overlay{0.f, 0.f, 0.f, 0.f};
    if (layers && ui != nullptr) {
        auto top = ui->read(coord);
        overlay = {top.x, top.y, top.z, top.w};
        coverage = overlay[3];
        norm = lc::max(lc::max(overlay[0], overlay[1]), lc::max(overlay[2], coverage));
    }
    for (uint32_t k = 0; k < 3; ++k) {
        light[k] = lc::select(DecodeSrgb(src[k]), src[k], params.LinearSource != 0) * params.PaperScale;
        if (layers) {
            auto uiLinear = DecodeSrgb(overlay[k] / lc::max(norm, 0.0001f)) * norm;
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
    std::array<lc::Float, 3> outRgb;
    for (uint32_t k = 0; k < 3; ++k) {
        auto c = light[0] * kMatrix[k][0] + light[1] * kMatrix[k][1] + light[2] * kMatrix[k][2];
        auto p = lc::pow(lc::saturate(c * 0.008f), 2610.f / 16384.f);
        auto pq = lc::pow((3424.f / 4096.f + (2413.f / 128.f) * p) / (1.f + (2392.f / 128.f) * p), 2523.f / 32.f);
        auto hdr = lc::select(lc::saturate(pq + dither), light[k], params.Encoding == 1);
        outRgb[k] = lc::select(lc::select(hdr, EncodeSrgb(light[k]), params.Encoding == 0), src[k], bypass);
    }
    return lc::make_float4(outRgb[0], outRgb[1], outRgb[2], lc::select(1.f, pixel.w, bypass));
}

lc::RasterStageKernel<luisa::float4(OutputScreenVertexIn)> MakeScreenVertexKernel() {
    return [](const lc::Var<OutputScreenVertexIn>& in) {
        return lc::make_float4(
            lc::select(-1.f, 3.f, in.VertexId == 1u),
            lc::select(-1.f, 3.f, in.VertexId == 2u),
            0.f,
            1.f);
    };
}

bool CompileImmediateOutput(const LuisaTargetConfig& target, LuisaCompiledArtifact& out, std::string& error) {
    auto vs = MakeScreenVertexKernel();
    lc::RasterStageKernel<luisa::float4(luisa::float4, OutputParameters, lc::Image<float>)> ps =
        [](const lc::Var<luisa::float4>& pos, const lc::Var<OutputParameters>& params, lc::ImageVar<float> scene) {
            return ShadeOutput(pos, params, scene, false, nullptr);
        };
    return detail::CompileLuisaRasterKernel<ImmediateOutputSignature>(target, vs, ps, out, error);
}

bool CompileLayeredHdrOutput(const LuisaTargetConfig& target, LuisaCompiledArtifact& out, std::string& error) {
    auto vs = MakeScreenVertexKernel();
    lc::RasterStageKernel<luisa::float4(luisa::float4, OutputParameters, lc::Image<float>, lc::Image<float>)> ps =
        [](const lc::Var<luisa::float4>& pos, const lc::Var<OutputParameters>& params,
           lc::ImageVar<float> scene, lc::ImageVar<float> ui) {
            return ShadeOutput(pos, params, scene, true, &ui);
        };
    return detail::CompileLuisaRasterKernel<LayeredHdrOutputSignature>(target, vs, ps, out, error);
}

bool CompileUiMirror(const LuisaTargetConfig& target, LuisaCompiledArtifact& out, std::string& error) {
    auto vs = MakeScreenVertexKernel();
    lc::RasterStageKernel<luisa::float4(luisa::float4, lc::Image<float>)> ps =
        [](const lc::Var<luisa::float4>& pos, lc::ImageVar<float> ui) {
            return ui.read(lc::make_uint2(lc::cast<uint32_t>(pos.x), lc::cast<uint32_t>(pos.y)));
        };
    return detail::CompileLuisaRasterKernel<UiMirrorSignature>(target, vs, ps, out, error);
}

}  // namespace

LuisaRasterShaderDesc<ImmediateOutputSignature> ImmediateOutputShaderDesc() noexcept {
    return {"luciora:output/immediate", &CompileImmediateOutput};
}

LuisaRasterShaderDesc<LayeredHdrOutputSignature> LayeredHdrOutputShaderDesc() noexcept {
    return {"luciora:output/hdr_layers", &CompileLayeredHdrOutput};
}

LuisaRasterShaderDesc<UiMirrorSignature> UiMirrorShaderDesc() noexcept {
    return {"luciora:output/ui_mirror", &CompileUiMirror};
}

}  // namespace luciora::compiler
