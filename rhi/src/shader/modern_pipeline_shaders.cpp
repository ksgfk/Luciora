#include <luciora/shader/modern_pipeline_shaders.h>
#include <luciora/shader/dsl_rhi_intrinsics.h>
#include <array>

namespace luciora::compiler {
namespace {
struct ModernVertexIn {
    uint32_t vertex_id;
    [[nodiscard]] static auto luisa_compute_member_attributes() noexcept {
        return std::array{SemanticAttribute("SV_VertexID")};
    }
};

struct ModernFragIn {
    luisa::float4 position;
    [[nodiscard]] static auto luisa_compute_member_attributes() noexcept {
        return std::array{SemanticAttribute("SV_Position")};
    }
};
}  // namespace
}  // namespace luciora::compiler

LUISA_STRUCT(luciora::compiler::ModernResolveParams, ExposureScale, TonemapMode, DebugView, HasEnv, SunDir, RainLevel, SkyColor, Pad) {};
LUISA_STRUCT(luciora::compiler::ModernVertexIn, vertex_id) {};
LUISA_STRUCT(luciora::compiler::ModernFragIn, position) {};

namespace luciora::compiler {
namespace {
Float EncodeSrgb(Real channel) {
    auto x = lc::abs(channel);
    auto y = lc::select(1.055f * lc::pow(x, 1.f / 2.4f) - 0.055f, x * 12.92f, x < 0.0031308f);
    return lc::select(y, -y, channel < 0.f);
}

Float3 TonemapAces(Float3 x) {
    auto a = x * (2.51f * x + 0.03f);
    auto b = x * (2.43f * x + 0.59f) + 0.14f;
    return lc::saturate(a / lc::max(b, lc::make_float3(0.0001f)));
}

Float3 TonemapNeutral(Float3 x) {
    constexpr float start = 0.76f;
    auto peak = lc::max(x.x, lc::max(x.y, x.z));
    auto compressed = lc::select(peak, 1.f - (0.24f * 0.24f) / (peak + 0.24f - start), peak > start);
    auto scale = lc::select(1.f, compressed / lc::max(peak, 0.0001f), peak > start);
    return lc::saturate(x * scale);
}

Float3 HashColor(Word id) {
    auto h = id * 747796405u + 2891336453u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    h = (h >> 22u) ^ h;
    return lc::make_float3(
        lc::cast<float>(h & 255u) / 255.f,
        lc::cast<float>((h >> 8u) & 255u) / 255.f,
        lc::cast<float>((h >> 16u) & 255u) / 255.f);
}

UInt2 ScaleCoord(lc::Expr<luisa::uint2> px, lc::Expr<luisa::uint2> dstSize, lc::Expr<luisa::uint2> srcSize) {
    auto sx = lc::min((px.x * srcSize.x) / lc::max(dstSize.x, 1u), lc::max(srcSize.x, 1u) - 1u);
    auto sy = lc::min((px.y * srcSize.y) / lc::max(dstSize.y, 1u), lc::max(srcSize.y, 1u) - 1u);
    return lc::make_uint2(sx, sy);
}
}  // namespace

void AddModernPipelineShaders(std::vector<Builtin>& result, bool d3d) {
    lc::RasterStageKernel<luisa::float4(ModernVertexIn)> screenVs = [](lc::Var<ModernVertexIn> in) {
        return lc::make_float4(lc::select(-1.f, 3.f, in.vertex_id == 1u), lc::select(-1.f, 3.f, in.vertex_id == 2u), 0.f, 1.f);
    };
    const Stage vs = CompileRaster({.Pixel = false, .PreciseMath = true, .HasStageInput = true, .Bindings = {}, .ExtraResources = {}}, d3d, screenVs);

    // Mid-frame depth probe: reads MainDepth as SRV between opaque and translucent passes.
    lc::RasterStageKernel<luisa::float4(ModernFragIn, lc::Image<float>)> probePs =
        [](lc::Var<ModernFragIn> in, const lc::Var<lc::Image<float>>& mainDepth) {
            auto p = lc::make_uint2(lc::cast<uint32_t>(in.position.x), lc::cast<uint32_t>(in.position.y));
            auto sz = mainDepth.size();
            auto maxP = lc::make_uint2(lc::max(sz.x, 1u) - 1u, lc::max(sz.y, 1u) - 1u);
            auto d = mainDepth.read(p).x;
            auto dx = mainDepth.read(lc::make_uint2(lc::min(p.x + 1u, maxP.x), p.y)).x - d;
            auto dy = mainDepth.read(lc::make_uint2(p.x, lc::min(p.y + 1u, maxP.y))).x - d;
            auto edge = lc::saturate((lc::abs(dx) + lc::abs(dy)) * 32.f);
            auto vis = lc::pow(lc::saturate(d), 0.25f);
            return lc::make_float4(d, vis, edge, 1.f);
        };
    const NativeStageSpec probeSpec{
        .Pixel = true,
        .Bindings = {{2, 0, "MainDepth"}},
        .ExtraResources = {},
    };
    result.push_back({"luciora:modern", "luciora:modern_depth_probe", vs, CompileRaster(probeSpec, d3d, probePs)});

    // Final HDR tonemap + pipeline-owned AOV diagnostic pass.
    lc::RasterStageKernel<luisa::float4(ModernFragIn, lc::Image<float>, lc::Image<float>, lc::Image<float>, lc::Image<float>,
                                        lc::Image<float>, lc::Image<float>, lc::Image<float>, lc::Image<float>,
                                        lc::ByteBuffer, lc::Image<uint32_t>, ModernResolveParams)>
        resolvePs = [](lc::Var<ModernFragIn> in,
                       const lc::Var<lc::Image<float>>& hdrColor,
                       const lc::Var<lc::Image<float>>& reactive,
                       const lc::Var<lc::Image<float>>& depthProbe,
                       const lc::Var<lc::Image<float>>& mainDepth,
                       const lc::Var<lc::Image<float>>& blockAtlas,
                       const lc::Var<lc::Image<float>>& lightmap,
                       const lc::Var<lc::Image<float>>& normalAtlas,
                       const lc::Var<lc::Image<float>>& specularAtlas,
                       const lc::Var<lc::ByteBuffer>& materials,
                       const lc::Var<lc::Image<uint32_t>>& materialLut,
                       lc::Var<ModernResolveParams> params) {
            (void)blockAtlas;
            (void)lightmap;
            (void)materials;
            auto p = lc::make_uint2(lc::cast<uint32_t>(in.position.x), lc::cast<uint32_t>(in.position.y));
            auto screenSize = hdrColor.size();
            auto mode = params.DebugView;
            Float3 outRgb = lc::make_float3(0.f);

            lc::if_(mode == 0u, [&] {
                auto linear = hdrColor.read(p).xyz() * params.ExposureScale;
                Float3 mapped = lc::saturate(linear);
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
    const NativeStageSpec resolveSpec{
        .Pixel = true,
        .Bindings = {
            {2, 0, "HdrSceneColor"},
            {2, 1, "ReactiveMask"},
            {2, 2, "DepthProbe"},
            {2, 3, "MainDepth"},
            {2, 4, "BlockAtlas"},
            {2, 5, "Lightmap"},
            {2, 6, "NormalAtlas"},
            {2, 7, "SpecularAtlas"},
            {2, 8, "Materials"},
            {2, 9, "MaterialLut"},
            {2, 10, "ModernParams"},
        },
        .ExtraResources = {},
    };
    result.push_back({"luciora:modern", "luciora:modern_resolve", vs, CompileRaster(resolveSpec, d3d, resolvePs)});
}
}  // namespace luciora::compiler
