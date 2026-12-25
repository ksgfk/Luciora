#include <luciora/shader/modern_pipeline_shaders.h>

#include "builtin_shader_common.h"
#include "luisa_dsl_compile.h"

LUISA_STRUCT(luciora::compiler::ModernResolveParams,
             ExposureScale, TonemapMode, DebugView, HasEnv, SunDir, RainLevel, SkyColor, Pad){};

namespace luciora::compiler {
namespace {

using namespace luisa::compute;  // NOLINT(google-build-using-namespace)

bool CompileWorldCanvas(const LuisaTargetConfig& target, LuisaCompiledArtifact& out, std::string& error) {
    auto vs = MakeScreenVertexKernel();
    RasterStageKernel<float4(float4, Image<float>)> ps =
        [](const Var<float4>& pos, ImageVar<float> scene) {
            auto decodeSrgb = MakeDecodeSrgbCallable();
            $float4 pixel = scene.read(make_uint2(cast<uint32_t>(pos.x), cast<uint32_t>(pos.y)));
            return make_float4(decodeSrgb(pixel.x), decodeSrgb(pixel.y), decodeSrgb(pixel.z), 1.f);
        };
    return detail::CompileLuisaRasterKernel<WorldCanvasSignature>(target, vs, ps, out, error);
}

bool CompileModernDepthProbe(const LuisaTargetConfig& target, LuisaCompiledArtifact& out, std::string& error) {
    auto vs = MakeScreenVertexKernel();
    RasterStageKernel<float4(float4, Image<float>)> ps =
        [](const Var<float4>& pos, ImageVar<float> probeDepth) {
            $uint2 p = make_uint2(cast<uint32_t>(pos.x), cast<uint32_t>(pos.y));
            $uint2 sz = probeDepth.size();
            $uint2 maxP = make_uint2(max(sz.x, 1u) - 1u, max(sz.y, 1u) - 1u);
            $float d = probeDepth.read(p).x;
            $float dx = probeDepth.read(make_uint2(min(p.x + 1u, maxP.x), p.y)).x - d;
            $float dy = probeDepth.read(make_uint2(p.x, min(p.y + 1u, maxP.y))).x - d;
            $float edge = saturate((abs(dx) + abs(dy)) * 32.f);
            $float vis = pow(saturate(d), 0.25f);
            return make_float4(d, vis, edge, 1.f);
        };
    return detail::CompileLuisaRasterKernel<ModernDepthProbeSignature>(target, vs, ps, out, error);
}

bool CompileModernResolve(const LuisaTargetConfig& target, LuisaCompiledArtifact& out, std::string& error) {
    auto vs = MakeScreenVertexKernel();
    RasterStageKernel<float4(float4, ModernResolveParams,
                             Image<float>, Image<float>, Image<float>,
                             Image<float>, Image<float>, Image<float>,
                             Image<uint32_t>)>
        ps =
            [](const Var<float4>& pos,
               const Var<ModernResolveParams>& params,
               ImageVar<float> hdrColor,
               ImageVar<float> reactive,
               ImageVar<float> depthProbe,
               ImageVar<float> mainDepth,
               ImageVar<float> normalAtlas,
               ImageVar<float> specularAtlas,
               ImageVar<uint32_t> materialLut) {
                auto encodeSrgb = MakeEncodeSrgbCallable();
                auto tonemapAces = Callable{[](const Float3& x) noexcept {
                    $float3 a = x * (2.51f * x + 0.03f);
                    $float3 b = x * (2.43f * x + 0.59f) + 0.14f;
                    return saturate(a / luisa::compute::max(b, make_float3(0.0001f)));
                }};
                auto tonemapNeutral = Callable{[](const Float3& x) noexcept {
                    constexpr float kStart = 0.76f;
                    $float peak = luisa::compute::max(x.x, luisa::compute::max(x.y, x.z));
                    $float compressed = select(peak, 1.f - (0.24f * 0.24f) / (peak + 0.24f - kStart), peak > kStart);
                    $float scale = select(1.f, compressed / luisa::compute::max(peak, 0.0001f), peak > kStart);
                    return saturate(x * scale);
                }};
                auto hashColor = Callable{[](const UInt& id) noexcept {
                    $uint h = id * 747796405u + 2891336453u;
                    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
                    h = (h >> 22u) ^ h;
                    return make_float3(
                        cast<float>(h & 255u) / 255.f,
                        cast<float>((h >> 8u) & 255u) / 255.f,
                        cast<float>((h >> 16u) & 255u) / 255.f);
                }};
                auto scaleCoord = Callable{[](const UInt2& px, const UInt2& dstSize, const UInt2& srcSize) noexcept {
                    $uint sx = min((px.x * srcSize.x) / max(dstSize.x, 1u), max(srcSize.x, 1u) - 1u);
                    $uint sy = min((px.y * srcSize.y) / max(dstSize.y, 1u), max(srcSize.y, 1u) - 1u);
                    return make_uint2(sx, sy);
                }};

                $uint2 p = make_uint2(cast<uint32_t>(pos.x), cast<uint32_t>(pos.y));
                $uint2 screenSize = hdrColor.size();
                $float3 outRgb = make_float3(0.f);

                $switch(params.DebugView) {
                    $case(0u) {
                        $float3 linear = hdrColor.read(p).xyz() * params.ExposureScale;
                        $float3 mapped = saturate(linear);
                        $if(params.TonemapMode == 0u) {
                            mapped = tonemapNeutral(linear);
                        }
                        $elif(params.TonemapMode == 1u) {
                            mapped = tonemapAces(linear);
                        };
                        outRgb = make_float3(encodeSrgb(mapped.x), encodeSrgb(mapped.y), encodeSrgb(mapped.z));
                    };
                    $case(1u) {
                        $float4 probe = depthProbe.read(p);
                        $float cur = mainDepth.read(p).x;
                        outRgb = make_float3(probe.y, cur, probe.z);
                    };
                    $case(2u) {
                        $uint2 uv = scaleCoord(p, screenSize, materialLut.size());
                        $uint matId = materialLut.read(uv).x;
                        outRgb = select(hashColor(matId), make_float3(0.05f, 0.05f, 0.08f), matId == 0u);
                    };
                    $case(3u) {
                        $uint2 uv = scaleCoord(p, screenSize, normalAtlas.size());
                        outRgb = normalAtlas.read(uv).xyz();
                    };
                    $case(4u) {
                        $uint2 uv = scaleCoord(p, screenSize, specularAtlas.size());
                        $float4 spec = specularAtlas.read(uv);
                        outRgb = make_float3(spec.x, spec.y, spec.z);
                    };
                    $case(5u) {
                        $uint2 uv = scaleCoord(p, screenSize, normalAtlas.size());
                        $float ao = normalAtlas.read(uv).z;
                        outRgb = make_float3(ao);
                    };
                    $case(6u) {
                        $float r = reactive.read(p).x;
                        outRgb = make_float3(r, r * 0.25f, 1.f - r);
                    };
                    $case(7u) {
                        $float u = (cast<float>(p.x) + 0.5f) / cast<float>(max(screenSize.x, 1u)) * 2.f - 1.f;
                        $float v = 1.f - (cast<float>(p.y) + 0.5f) / cast<float>(max(screenSize.y, 1u)) * 2.f;
                        $float3 dir = normalize(make_float3(u, v, 1.f));
                        $float3 sun = make_float3(params.SunDir[0], params.SunDir[1], params.SunDir[2]);
                        $float3 sky = make_float3(params.SkyColor[0], params.SkyColor[1], params.SkyColor[2]);
                        $float sunDot = saturate(dot(dir, sun));
                        $float sunDisc = pow(sunDot, 24.f) * select(0.f, 1.f, params.HasEnv != 0u);
                        outRgb = saturate(sky * (1.f - 0.5f * params.RainLevel) + make_float3(1.f, 0.9f, 0.6f) * sunDisc);
                    };
                    $default {
                        outRgb = make_float3(0.f);
                    };
                };
                return make_float4(outRgb.x, outRgb.y, outRgb.z, 1.f);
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
