#include <luciora/shader/modern_pipeline_shaders.h>

#include "luisa_dsl_compile.h"

#include <array>

namespace luciora::compiler {
namespace {

struct ModernScreenVertexIn {
    uint32_t VertexId;
    [[nodiscard]] static auto luisa_compute_member_attributes() noexcept {
        return std::array{luisa::compute::Attribute{"vertex_id", ""}};
    }
};

}  // namespace
}  // namespace luciora::compiler

LUISA_STRUCT(luciora::compiler::ModernResolveParams,
             ExposureScale, TonemapMode, DebugView, HasEnv, SunDir, RainLevel, SkyColor, Pad){};
LUISA_STRUCT(luciora::compiler::ModernScreenVertexIn, VertexId){};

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

lc::Float3 TonemapAces(lc::Expr<luisa::float3> x) {
    auto a = x * (2.51f * x + 0.03f);
    auto b = x * (2.43f * x + 0.59f) + 0.14f;
    return lc::saturate(a / lc::max(b, lc::make_float3(0.0001f)));
}

lc::Float3 TonemapNeutral(lc::Expr<luisa::float3> x) {
    constexpr float kStart = 0.76f;
    auto peak = lc::max(x.x, lc::max(x.y, x.z));
    auto compressed = lc::select(peak, 1.f - (0.24f * 0.24f) / (peak + 0.24f - kStart), peak > kStart);
    auto scale = lc::select(1.f, compressed / lc::max(peak, 0.0001f), peak > kStart);
    return lc::saturate(x * scale);
}

lc::Float3 HashColor(lc::Expr<uint32_t> id) {
    auto h = id * 747796405u + 2891336453u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    h = (h >> 22u) ^ h;
    return lc::make_float3(
        lc::cast<float>(h & 255u) / 255.f,
        lc::cast<float>((h >> 8u) & 255u) / 255.f,
        lc::cast<float>((h >> 16u) & 255u) / 255.f);
}

lc::UInt2 ScaleCoord(lc::Expr<luisa::uint2> px, lc::Expr<luisa::uint2> dstSize, lc::Expr<luisa::uint2> srcSize) {
    auto sx = lc::min((px.x * srcSize.x) / lc::max(dstSize.x, 1u), lc::max(srcSize.x, 1u) - 1u);
    auto sy = lc::min((px.y * srcSize.y) / lc::max(dstSize.y, 1u), lc::max(srcSize.y, 1u) - 1u);
    return lc::make_uint2(sx, sy);
}

lc::RasterStageKernel<luisa::float4(ModernScreenVertexIn)> MakeScreenVertexKernel() {
    return [](const lc::Var<ModernScreenVertexIn>& in) {
        return lc::make_float4(
            lc::select(-1.f, 3.f, in.VertexId == 1u),
            lc::select(-1.f, 3.f, in.VertexId == 2u),
            0.f,
            1.f);
    };
}

bool CompileWorldCanvas(const LuisaTargetConfig& target, LuisaCompiledArtifact& out, std::string& error) {
    auto vs = MakeScreenVertexKernel();
    lc::RasterStageKernel<luisa::float4(luisa::float4, lc::Image<float>)> ps =
        [](const lc::Var<luisa::float4>& pos, lc::ImageVar<float> scene) {
            auto pixel = scene.read(lc::make_uint2(lc::cast<uint32_t>(pos.x), lc::cast<uint32_t>(pos.y)));
            return lc::make_float4(DecodeSrgb(pixel.x), DecodeSrgb(pixel.y), DecodeSrgb(pixel.z), 1.f);
        };
    return detail::CompileLuisaRasterKernel<WorldCanvasSignature>(target, vs, ps, out, error);
}

bool CompileModernDepthProbe(const LuisaTargetConfig& target, LuisaCompiledArtifact& out, std::string& error) {
    auto vs = MakeScreenVertexKernel();
    lc::RasterStageKernel<luisa::float4(luisa::float4, lc::Image<float>)> ps =
        [](const lc::Var<luisa::float4>& pos, lc::ImageVar<float> probeDepth) {
            auto p = lc::make_uint2(lc::cast<uint32_t>(pos.x), lc::cast<uint32_t>(pos.y));
            auto sz = probeDepth.size();
            auto maxP = lc::make_uint2(lc::max(sz.x, 1u) - 1u, lc::max(sz.y, 1u) - 1u);
            auto d = probeDepth.read(p).x;
            auto dx = probeDepth.read(lc::make_uint2(lc::min(p.x + 1u, maxP.x), p.y)).x - d;
            auto dy = probeDepth.read(lc::make_uint2(p.x, lc::min(p.y + 1u, maxP.y))).x - d;
            auto edge = lc::saturate((lc::abs(dx) + lc::abs(dy)) * 32.f);
            auto vis = lc::pow(lc::saturate(d), 0.25f);
            return lc::make_float4(d, vis, edge, 1.f);
        };
    return detail::CompileLuisaRasterKernel<ModernDepthProbeSignature>(target, vs, ps, out, error);
}

bool CompileModernResolve(const LuisaTargetConfig& target, LuisaCompiledArtifact& out, std::string& error) {
    auto vs = MakeScreenVertexKernel();
    lc::RasterStageKernel<luisa::float4(luisa::float4, ModernResolveParams,
                                        lc::Image<float>, lc::Image<float>, lc::Image<float>,
                                        lc::Image<float>, lc::Image<float>, lc::Image<float>,
                                        lc::Image<uint32_t>)>
        ps =
            [](const lc::Var<luisa::float4>& pos,
               const lc::Var<ModernResolveParams>& params,
               lc::ImageVar<float> hdrColor,
               lc::ImageVar<float> reactive,
               lc::ImageVar<float> depthProbe,
               lc::ImageVar<float> mainDepth,
               lc::ImageVar<float> normalAtlas,
               lc::ImageVar<float> specularAtlas,
               lc::ImageVar<uint32_t> materialLut) {
                auto p = lc::make_uint2(lc::cast<uint32_t>(pos.x), lc::cast<uint32_t>(pos.y));
                auto screenSize = hdrColor.size();
                auto mode = params.DebugView;
                lc::Float3 outRgb = lc::make_float3(0.f);

                lc::if_(mode == 0u, [&] {
                    auto linear = hdrColor.read(p).xyz() * params.ExposureScale;
                    lc::Float3 mapped = lc::saturate(linear);
                    lc::if_(params.TonemapMode == 0u, [&] { mapped = TonemapNeutral(linear); });
                    lc::if_(params.TonemapMode == 1u, [&] { mapped = TonemapAces(linear); });
                    outRgb = lc::make_float3(EncodeSrgb(mapped.x), EncodeSrgb(mapped.y), EncodeSrgb(mapped.z));
                });
                lc::if_(mode == 1u, [&] {
                    auto probe = depthProbe.read(p);
                    auto cur = mainDepth.read(p).x;
                    outRgb = lc::make_float3(probe.y, cur, probe.z);
                });
                lc::if_(mode == 2u, [&] {
                    auto uv = ScaleCoord(p, screenSize, materialLut.size());
                    auto matId = materialLut.read(uv).x;
                    outRgb = lc::select(HashColor(matId), lc::make_float3(0.05f, 0.05f, 0.08f), matId == 0u);
                });
                lc::if_(mode == 3u, [&] {
                    auto uv = ScaleCoord(p, screenSize, normalAtlas.size());
                    outRgb = normalAtlas.read(uv).xyz();
                });
                lc::if_(mode == 4u, [&] {
                    auto uv = ScaleCoord(p, screenSize, specularAtlas.size());
                    auto spec = specularAtlas.read(uv);
                    outRgb = lc::make_float3(spec.x, spec.y, spec.z);
                });
                lc::if_(mode == 5u, [&] {
                    auto uv = ScaleCoord(p, screenSize, normalAtlas.size());
                    auto ao = normalAtlas.read(uv).z;
                    outRgb = lc::make_float3(ao);
                });
                lc::if_(mode == 6u, [&] {
                    auto r = reactive.read(p).x;
                    outRgb = lc::make_float3(r, r * 0.25f, 1.f - r);
                });
                lc::if_(mode == 7u, [&] {
                    auto u = (lc::cast<float>(p.x) + 0.5f) / lc::cast<float>(lc::max(screenSize.x, 1u)) * 2.f - 1.f;
                    auto v = 1.f - (lc::cast<float>(p.y) + 0.5f) / lc::cast<float>(lc::max(screenSize.y, 1u)) * 2.f;
                    auto dir = lc::normalize(lc::make_float3(u, v, 1.f));
                    auto sun = lc::make_float3(params.SunDir[0], params.SunDir[1], params.SunDir[2]);
                    auto sky = lc::make_float3(params.SkyColor[0], params.SkyColor[1], params.SkyColor[2]);
                    auto sunDot = lc::saturate(lc::dot(dir, sun));
                    auto sunDisc = lc::pow(sunDot, 24.f) * lc::select(0.f, 1.f, params.HasEnv != 0u);
                    outRgb = lc::saturate(sky * (1.f - 0.5f * params.RainLevel) + lc::make_float3(1.f, 0.9f, 0.6f) * sunDisc);
                });
                return lc::make_float4(outRgb.x, outRgb.y, outRgb.z, 1.f);
            };
    return detail::CompileLuisaRasterKernel<ModernResolveSignature>(target, vs, ps, out, error);
}

}  // namespace

LuisaRasterShaderDesc<WorldCanvasSignature> WorldCanvasShaderDesc() noexcept {
    return {"luciora:modern/world_canvas", &CompileWorldCanvas};
}

LuisaRasterShaderDesc<ModernDepthProbeSignature> ModernDepthProbeShaderDesc() noexcept {
    return {"luciora:modern/depth_probe", &CompileModernDepthProbe};
}

LuisaRasterShaderDesc<ModernResolveSignature> ModernResolveShaderDesc() noexcept {
    return {"luciora:modern/resolve", &CompileModernResolve};
}

}  // namespace luciora::compiler
