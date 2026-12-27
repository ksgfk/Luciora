#include "shader/builtin_output_shaders.h"

#include "builtin_shader_common.h"
#include "compiler/luisa_dsl_compile.h"

#include <array>

LUISA_STRUCT(luciora::shaders::OutputParameters,
             FlipHeight, LinearSource, Encoding, PaperScale,
             SrcWidth, SrcHeight, DstWidth, DstHeight, UiScale, Pad){};

namespace luciora::shaders {
namespace {

using namespace luisa::compute;  // NOLINT(google-build-using-namespace)

Float4 ShadeOutput(const Var<float4>& fragPos,
                   const Var<OutputParameters>& params,
                   const ImageVar<float>& scene,
                   bool layers,
                   const ImageVar<float>* ui) {
    auto decodeSrgb = MakeDecodeSrgbCallable();
    auto encodeSrgb = MakeEncodeSrgbCallable();
    auto scaleAxis = Callable{[](const Int& p, const Int& src, const Int& dst) noexcept {
        $int scaled = clamp((p * src) / max(dst, 1), 0, src - 1);
        return select(p, scaled, src > 0);
    }};

    $int px = cast<int32_t>(fragPos.x);
    $int py = cast<int32_t>(fragPos.y);
    $int x = scaleAxis(px, params.SrcWidth, params.DstWidth);
    $int y = scaleAxis(py, params.SrcHeight, params.DstHeight);
    $int height = select(params.FlipHeight, params.SrcHeight, params.SrcHeight > 0);
    y = select(y, height - 1 - y, params.FlipHeight > 0);

    $uint2 coord = make_uint2(cast<uint32_t>(x), cast<uint32_t>(y));
    $float4 pixel = scene.read(coord);
    $bool bypass = (params.Encoding == 0) & (params.LinearSource == 0);
    std::array<Float, 3> src{pixel.x, pixel.y, pixel.z};
    std::array<Float, 3> light;
    $float coverage = 0.f;
    $float norm = 0.f;
    std::array<Float, 4> overlay{0.f, 0.f, 0.f, 0.f};
    if (layers && ui != nullptr) {
        $float4 top = ui->read(coord);
        overlay = {top.x, top.y, top.z, top.w};
        coverage = overlay[3];
        norm = max(max(overlay[0], overlay[1]), max(overlay[2], coverage));
    }
    for (uint32_t k = 0; k < 3; ++k) {
        light[k] = select(decodeSrgb(src[k]), src[k], params.LinearSource != 0) * params.PaperScale;
        if (layers) {
            $float uiLinear = decodeSrgb(overlay[k] / max(norm, 0.0001f)) * norm;
            light[k] = light[k] * (1.f - coverage) + select(0.f, uiLinear, norm > 0.0001f) * params.UiScale;
        }
    }
    $uint seed = cast<uint32_t>(x) * 1664525u + cast<uint32_t>(y) * 1013904223u;
    seed = (seed ^ (seed >> 16u)) * 2246822519u;
    $float dither = (cast<float>(seed & 1023u) - cast<float>((seed >> 16u) & 1023u)) / (1023.f * 1023.f);
    constexpr float kMatrix[][3] = {
        {0.627404f, 0.329283f, 0.043313f},
        {0.069097f, 0.919540f, 0.011362f},
        {0.016392f, 0.088013f, 0.895595f},
    };
    std::array<Float, 3> outRgb;
    for (uint32_t k = 0; k < 3; ++k) {
        $float c = light[0] * kMatrix[k][0] + light[1] * kMatrix[k][1] + light[2] * kMatrix[k][2];
        $float p = pow(saturate(c * 0.008f), 2610.f / 16384.f);
        $float pq = pow((3424.f / 4096.f + (2413.f / 128.f) * p) / (1.f + (2392.f / 128.f) * p), 2523.f / 32.f);
        $float hdr = select(saturate(pq + dither), light[k], params.Encoding == 1);
        outRgb[k] = select(select(hdr, encodeSrgb(light[k]), params.Encoding == 0), src[k], bypass);
    }
    return make_float4(outRgb[0], outRgb[1], outRgb[2], select(1.f, pixel.w, bypass));
}

bool CompileImmediateOutput(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    auto vs = MakeScreenVertexKernel();
    RasterStageKernel<float4(float4, OutputParameters, Image<float>)> ps =
        [](const Var<float4>& pos, const Var<OutputParameters>& params, ImageVar<float> scene) {
            return ShadeOutput(pos, params, scene, false, nullptr);
        };
    return compiler::CompileLuisaRasterKernel<ImmediateOutputSignature>(target, vs, ps, out, error);
}

bool CompileLayeredHdrOutput(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    auto vs = MakeScreenVertexKernel();
    RasterStageKernel<float4(float4, OutputParameters, Image<float>, Image<float>)> ps =
        [](const Var<float4>& pos, const Var<OutputParameters>& params,
           ImageVar<float> scene, ImageVar<float> ui) {
            return ShadeOutput(pos, params, scene, true, &ui);
        };
    return compiler::CompileLuisaRasterKernel<LayeredHdrOutputSignature>(target, vs, ps, out, error);
}

bool CompileUiMirror(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    auto vs = MakeScreenVertexKernel();
    RasterStageKernel<float4(float4, Image<float>)> ps =
        [](const Var<float4>& pos, ImageVar<float> ui) {
            return ui.read(make_uint2(cast<uint32_t>(pos.x), cast<uint32_t>(pos.y)));
        };
    return compiler::CompileLuisaRasterKernel<UiMirrorSignature>(target, vs, ps, out, error);
}

}  // namespace

compiler::LuisaRasterShaderDesc<ImmediateOutputSignature> ImmediateOutputShaderDesc() noexcept {
    return {"luciora:output/immediate", &CompileImmediateOutput};
}

compiler::LuisaRasterShaderDesc<LayeredHdrOutputSignature> LayeredHdrOutputShaderDesc() noexcept {
    return {"luciora:output/hdr_layers", &CompileLayeredHdrOutput};
}

compiler::LuisaRasterShaderDesc<UiMirrorSignature> UiMirrorShaderDesc() noexcept {
    return {"luciora:output/ui_mirror", &CompileUiMirror};
}

}  // namespace luciora::shaders
