#include <luciora/shader/builtin_terrain_shaders.h>

#include "luisa_dsl_compile.h"

#include <array>

namespace luciora::compiler {
namespace {

luisa::compute::Attribute SemanticAttr(const char* name) {
    return luisa::compute::Attribute{name, ""};
}

struct TerrainVertexIn {
    luisa::int3 Origin;
    float Visibility;
    luisa::uint2 Offsets;
    uint32_t VertexId;
    [[nodiscard]] static auto luisa_compute_member_attributes() noexcept {
        return std::array{SemanticAttr("position"), SemanticAttr("normal"),
                          SemanticAttr("tangent"), SemanticAttr("vertex_id")};
    }
};

struct TerrainDepthVertexIn {
    luisa::int3 Origin;
    luisa::uint2 Offsets;
    uint32_t VertexId;
    [[nodiscard]] static auto luisa_compute_member_attributes() noexcept {
        return std::array{SemanticAttr("position"), SemanticAttr("tangent"),
                          SemanticAttr("vertex_id")};
    }
};

struct RigidDepthVertexIn {
    luisa::float3 Position;
    luisa::float4 Col0;
    luisa::float4 Col1;
    luisa::float4 Col2;
    luisa::float4 Col3;
    [[nodiscard]] static auto luisa_compute_member_attributes() noexcept {
        return std::array{SemanticAttr("position"), SemanticAttr("normal"),
                          SemanticAttr("tangent"), SemanticAttr("color"),
                          SemanticAttr("uv0")};
    }
};

struct TerrainVarying {
    luisa::float4 Position;
    luisa::float4 Color;
    luisa::float2 Uv;
    luisa::float2 Fog;
    float Visibility;
    LUISA_RASTER_VARYING_INTERPOLATION(
        CENTER_PERSPECTIVE,
        CENTER_PERSPECTIVE,
        CENTER_PERSPECTIVE,
        CENTER_PERSPECTIVE)
};

struct TerrainHdrOut {
    luisa::float4 Color;
    float Reactive;
};

}  // namespace
}  // namespace luciora::compiler

LUISA_STRUCT(luciora::compiler::TerrainParameters,
             Projection, Rotation, Camera, Cutoff, Fraction,
             ExtendedColor, Color, Fog, Pixel, Features, UseRgss){};
LUISA_STRUCT(luciora::compiler::TerrainVertexIn, Origin, Visibility, Offsets, VertexId){};
LUISA_STRUCT(luciora::compiler::TerrainDepthVertexIn, Origin, Offsets, VertexId){};
LUISA_STRUCT(luciora::compiler::RigidDepthVertexIn, Position, Col0, Col1, Col2, Col3){};
LUISA_STRUCT(luciora::compiler::TerrainVarying, Position, Color, Uv, Fog, Visibility){};
LUISA_STRUCT(luciora::compiler::TerrainHdrOut, Color, Reactive){};

namespace luciora::compiler {
namespace {

namespace lc = luisa::compute;
using Four = std::array<lc::Float, 4>;

Four Transform(const lc::Var<TerrainParameters>& params, bool projection, const Four& v) {
    Four out;
    for (uint32_t row = 0; row < 4; ++row) {
        auto acc = v[0] * (projection ? params.Projection[row] : params.Rotation[row]);
        for (uint32_t col = 1; col < 4; ++col) {
            acc += v[col] * (projection ? params.Projection[4 * col + row] : params.Rotation[4 * col + row]);
        }
        out[row] = acc;
    }
    return out;
}

lc::Float SrgbToLinear(lc::Expr<float> value) {
    return lc::select(lc::pow((lc::max(value, 0.f) + 0.055f) / 1.055f, 2.4f), value / 12.92f, value <= 0.04045f);
}

lc::Float UnpackByte(lc::Expr<uint32_t> value, uint32_t lane) {
    return lc::cast<float>((value >> (8u * lane)) & 255u);
}

lc::Float4 UnpackWord4(lc::Expr<uint32_t> word) {
    return lc::make_float4(UnpackByte(word, 0), UnpackByte(word, 1), UnpackByte(word, 2), UnpackByte(word, 3));
}

lc::SamplerFilter ResolveAtlasFilter(uint32_t filterMode, bool supportsAniso) noexcept {
    switch (filterMode) {
        case 0u: return lc::SamplerFilter::POINT;
        case 1u: return lc::SamplerFilter::LINEAR_POINT;
        case 2u: return lc::SamplerFilter::LINEAR_LINEAR;
        default: return supportsAniso ? lc::SamplerFilter::ANISOTROPIC : lc::SamplerFilter::LINEAR_LINEAR;
    }
}

lc::Var<TerrainVarying> ShadeTerrainVertex(const lc::Var<TerrainVertexIn>& in,
                                           const lc::Var<TerrainParameters>& params,
                                           const lc::BufferVar<luisa::uint4>& heap,
                                           const lc::ImageVar<float>& lightmap,
                                           bool d3d) {
    auto corner = in.VertexId & 3u;
    auto face = in.Offsets.x + (in.VertexId >> 2u) * 2u;
    auto a = heap.read(face);
    auto b = heap.read(face + 1u);
    auto address = in.Offsets.y + b.y * 8u + corner * 2u;
    auto p = heap.read(address);
    auto t = heap.read(address + 1u);

    Four pos;
    pos[0] = (UnpackByte(a.x, 0) - 7.f) / 15.f + lc::as<float>(p.x);
    pos[1] = (UnpackByte(a.x, 1) - 7.f) / 15.f + lc::as<float>(p.y);
    pos[2] = (UnpackByte(a.x, 2) - 7.f) / 15.f + lc::as<float>(p.z);
    for (uint32_t k = 0; k < 3; ++k) {
        auto cam = k == 0 ? params.Camera[0] : k == 1 ? params.Camera[1]
                                                      : params.Camera[2];
        auto ori = k == 0 ? in.Origin.x : k == 1 ? in.Origin.y
                                                 : in.Origin.z;
        auto frac = k == 0 ? params.Fraction[0] : k == 1 ? params.Fraction[1]
                                                         : params.Fraction[2];
        pos[k] = (pos[k] + lc::cast<float>(ori - cam)) - frac;
    }
    pos[3] = 1.f;
    auto clip = Transform(params, true, Transform(params, false, pos));
    if (d3d) clip[1] = -clip[1];

    auto brightness = lc::select(
                          lc::select(UnpackByte(a.z, 3), UnpackByte(a.z, 2), corner == 2u),
                          lc::select(UnpackByte(a.z, 1), UnpackByte(a.z, 0), corner == 0u),
                          corner < 2u) /
                      255.f;
    const auto extended = params.ExtendedColor != 0u;
    auto baseColor = lc::make_float4(
        UnpackByte(a.y, 1) / 255.f * brightness,
        UnpackByte(a.y, 2) / 255.f * brightness,
        UnpackByte(a.y, 3) / 255.f * brightness,
        lc::select(1.f, UnpackByte(a.y, 0) / 255.f, extended));
    auto tint = UnpackWord4(t.y) / 255.f;
    auto color = baseColor * lc::select(lc::make_float4(1.f), tint, extended);

    auto packed = lc::select(b.x, a.w, corner < 2u) >> ((corner & 1u) * 16u);
    auto lightUv = lc::make_float2(
        lc::clamp(UnpackByte(packed, 0) / 255.f + 0.03125f, 0.03125f, 0.96875f),
        lc::clamp(UnpackByte(packed, 1) / 255.f + 0.03125f, 0.03125f, 0.96875f));
    auto lighting = lightmap.sample(lightUv, 0.f, lc::SamplerFilter::LINEAR_POINT, lc::SamplerAddress::EDGE);
    auto xz = pos[0] * pos[0] + pos[2] * pos[2];
    auto distance = lc::sqrt(xz + pos[1] * pos[1]);
    lc::Var<TerrainVarying> out;
    out.Position = lc::make_float4(clip[0], clip[1], clip[2], clip[3]);
    out.Color = color * lighting;
    out.Uv = lc::make_float2(lc::as<float>(p.w), lc::as<float>(t.x));
    out.Fog = lc::make_float2(distance, lc::max(lc::sqrt(xz), lc::abs(pos[1])));
    out.Visibility = 1.f + (in.Visibility - 1.f) * lc::saturate((distance - 16.f) / 16.f);
    return out;
}

lc::Float4 ShadeTerrainPixel(const lc::Var<TerrainVarying>& in,
                             const lc::Var<TerrainParameters>& params,
                             const lc::ImageVar<float>& atlas,
                             const lc::ImageVar<float>& sky,
                             const lc::ImageVar<float>& clouds,
                             const lc::ImageVar<float>& cloudsDepth,
                             const lc::ImageVar<float>& waterMask,
                             bool cutout,
                             bool linear,
                             lc::SamplerFilter atlasFilter) {
    auto pixel = lc::make_float2(params.Pixel[0], params.Pixel[1]);
    auto dx = lc::ddx(in.Uv);
    auto dy = lc::ddy(in.Uv);
    auto size = lc::max(lc::sqrt(dx * dx + dy * dy), lc::make_float2(1e-12f));
    auto texel = in.Uv / pixel;
    auto center = lc::round(texel) - 0.5f;
    auto delta = lc::saturate((texel - center - 0.5f) * pixel / size + 0.5f);
    auto coord = (center + delta) * pixel;

    auto fog0 = lc::saturate((in.Fog.x - params.Fog[0]) / lc::max(0.00001f, params.Fog[1] - params.Fog[0]));
    auto fog1 = lc::saturate((in.Fog.y - params.Fog[2]) / lc::max(0.00001f, params.Fog[3] - params.Fog[2]));

    lc::Float4 color = atlas.sample(coord, dx, dy, atlasFilter, lc::SamplerAddress::EDGE);
    auto smooth = [](lc::Expr<float> t) {
        auto x = lc::saturate(t);
        return x * x * (3.f - 2.f * x);
    };
    lc::if_(params.UseRgss == 1u, [&] {
        auto minPixel = lc::min(pixel.x, pixel.y);
        auto blend = smooth(lc::max(size.x, size.y) / minPixel - 1.f);
        auto du = lc::sqrt(dx.x * dx.x + dx.y * dx.y);
        auto dv = lc::sqrt(dy.x * dy.x + dy.y * dy.y);
        auto level = lc::log2(lc::max(1.f, lc::sqrt(du * dv) / minPixel));
        auto low = lc::floor(level);
        constexpr float kOffsets[][2] = {{.125f, .375f}, {-.125f, -.375f}, {.375f, -.125f}, {-.375f, .125f}};
        lc::Float4 sum = lc::make_float4(0.f);
        for (const auto& offset : kOffsets) {
            auto sampleUv = in.Uv + lc::make_float2(offset[0], offset[1]) * pixel;
            auto a = atlas.sample(sampleUv, low, atlasFilter, lc::SamplerAddress::EDGE);
            auto b = atlas.sample(sampleUv, low + 1.f, atlasFilter, lc::SamplerAddress::EDGE);
            sum += lc::lerp(a, b, level - low);
        }
        color = lc::lerp(color, sum * 0.25f, blend);
    });
    color *= in.Color;
    if (cutout) {
        lc::if_(color.w < params.Cutoff, [&] { lc::raster_discard(); });
    }

    auto features = params.Features;
    auto px = lc::cast<uint32_t>(in.Position.x);
    auto py = lc::cast<uint32_t>(in.Position.y);
    auto pz = in.Position.z;
    lc::if_((features & 8u) != 0u, [&] {
        lc::if_(pz <= waterMask.read(lc::make_uint2(px, py)).x, [&] { lc::raster_discard(); });
    });

    auto fogValue = lc::max(fog0, fog1);
    auto backgroundFog = lc::max(smooth((fog0 - 0.9f) * 10.f), fog1);
    auto fogColor = lc::make_float3(params.Color[0], params.Color[1], params.Color[2]);
    lc::Float3 background = fogColor;
    lc::if_(((features & 1u) != 0u) & ((backgroundFog > 0.f) | (in.Visibility < 1.f)), [&] {
        background = sky.read(lc::make_uint2(px, py)).xyz();
        lc::if_((features & 6u) == 6u, [&] {
            auto cloud = clouds.read(lc::make_uint2(px, py));
            auto alpha = cloud.w;
            auto depth = cloudsDepth.read(lc::make_uint2(px, py)).x;
            auto behind = lc::select(0.f, alpha, pz >= depth);
            auto straight = cloud.xyz() / lc::select(1.f, alpha, alpha > 0.f);
            background = lc::lerp(background, straight, behind);
        });
    });

    auto target = lc::lerp(fogColor, background, backgroundFog);
    auto value = lc::lerp(background, lc::lerp(color.xyz(), target, fogValue), in.Visibility);
    if (linear) {
        return lc::make_float4(SrgbToLinear(value.x), SrgbToLinear(value.y), SrgbToLinear(value.z), color.w);
    }
    return lc::make_float4(value.x, value.y, value.z, color.w);
}

bool CompileRigidDepth(const LuisaTargetConfig& target, LuisaCompiledArtifact& out, std::string& error) {
    lc::RasterStageKernel<luisa::float4(RigidDepthVertexIn, TerrainParameters)> vs =
        [d3d = target.D3D12](const lc::Var<RigidDepthVertexIn>& in, const lc::Var<TerrainParameters>& params) {
            Four pos;
            pos[0] = in.Col3.x + in.Col0.x * in.Position.x + in.Col1.x * in.Position.y + in.Col2.x * in.Position.z;
            pos[1] = in.Col3.y + in.Col0.y * in.Position.x + in.Col1.y * in.Position.y + in.Col2.y * in.Position.z;
            pos[2] = in.Col3.z + in.Col0.z * in.Position.x + in.Col1.z * in.Position.y + in.Col2.z * in.Position.z;
            pos[3] = in.Col3.w + in.Col0.w * in.Position.x + in.Col1.w * in.Position.y + in.Col2.w * in.Position.z;
            auto clip = Transform(params, true, Transform(params, false, pos));
            if (d3d) clip[1] = -clip[1];
            return lc::make_float4(clip[0], clip[1], clip[2], clip[3]);
        };
    lc::RasterStageKernel<void(luisa::float4)> ps = [](const lc::Var<luisa::float4>&) {};
    return detail::CompileLuisaRasterKernel<RigidDepthSignature>(target, vs, ps, out, error);
}

bool CompileTerrainDepth(const LuisaTargetConfig& target, LuisaCompiledArtifact& out, std::string& error) {
    lc::RasterStageKernel<luisa::float4(TerrainDepthVertexIn, TerrainParameters, lc::Buffer<luisa::uint4>)> vs =
        [d3d = target.D3D12](const lc::Var<TerrainDepthVertexIn>& in,
                             const lc::Var<TerrainParameters>& params,
                             lc::BufferVar<luisa::uint4> heap) {
            auto corner = in.VertexId & 3u;
            auto face = in.Offsets.x + (in.VertexId >> 2u) * 2u;
            auto a = heap.read(face);
            auto b = heap.read(face + 1u);
            auto address = in.Offsets.y + b.y * 8u + corner * 2u;
            auto p = heap.read(address);
            Four pos;
            pos[0] = (UnpackByte(a.x, 0) - 7.f) / 15.f + lc::as<float>(p.x) +
                     lc::cast<float>(in.Origin.x - params.Camera[0]) - params.Fraction[0];
            pos[1] = (UnpackByte(a.x, 1) - 7.f) / 15.f + lc::as<float>(p.y) +
                     lc::cast<float>(in.Origin.y - params.Camera[1]) - params.Fraction[1];
            pos[2] = (UnpackByte(a.x, 2) - 7.f) / 15.f + lc::as<float>(p.z) +
                     lc::cast<float>(in.Origin.z - params.Camera[2]) - params.Fraction[2];
            pos[3] = 1.f;
            auto clip = Transform(params, true, Transform(params, false, pos));
            if (d3d) clip[1] = -clip[1];
            return lc::make_float4(clip[0], clip[1], clip[2], clip[3]);
        };
    lc::RasterStageKernel<void(luisa::float4)> ps = [](const lc::Var<luisa::float4>&) {};
    return detail::CompileLuisaRasterKernel<TerrainDepthSignature>(target, vs, ps, out, error);
}

bool CompileTerrainForward(const LuisaTargetConfig& target,
                           bool cutout,
                           bool hdr,
                           uint32_t filterMode,
                           LuisaCompiledArtifact& out,
                           std::string& error) {
    const auto atlasFilter = ResolveAtlasFilter(filterMode, target.SamplerAnisotropy);
    lc::RasterStageKernel<TerrainVarying(TerrainVertexIn, TerrainParameters, lc::Buffer<luisa::uint4>, lc::Image<float>)> vs =
        [d3d = target.D3D12](const lc::Var<TerrainVertexIn>& in,
                             const lc::Var<TerrainParameters>& params,
                             lc::BufferVar<luisa::uint4> heap,
                             lc::ImageVar<float> lightmap) {
            return ShadeTerrainVertex(in, params, heap, lightmap, d3d);
        };
    if (!hdr) {
        lc::RasterStageKernel<luisa::float4(TerrainVarying, TerrainParameters, lc::Image<float>,
                                            lc::Image<float>, lc::Image<float>, lc::Image<float>,
                                            lc::Image<float>)>
            ps =
                [cutout, atlasFilter](const lc::Var<TerrainVarying>& in,
                                      const lc::Var<TerrainParameters>& params,
                                      lc::ImageVar<float> atlas,
                                      lc::ImageVar<float> sky,
                                      lc::ImageVar<float> clouds,
                                      lc::ImageVar<float> cloudsDepth,
                                      lc::ImageVar<float> waterMask) {
                    return ShadeTerrainPixel(in, params, atlas, sky, clouds, cloudsDepth, waterMask, cutout, false, atlasFilter);
                };
        return detail::CompileLuisaRasterKernel<TerrainForwardSignature>(target, vs, ps, out, error);
    }
    lc::RasterStageKernel<TerrainHdrOut(TerrainVarying, TerrainParameters, lc::Image<float>,
                                        lc::Image<float>, lc::Image<float>, lc::Image<float>,
                                        lc::Image<float>)>
        ps =
            [cutout, atlasFilter](const lc::Var<TerrainVarying>& in,
                                  const lc::Var<TerrainParameters>& params,
                                  lc::ImageVar<float> atlas,
                                  lc::ImageVar<float> sky,
                                  lc::ImageVar<float> clouds,
                                  lc::ImageVar<float> cloudsDepth,
                                  lc::ImageVar<float> waterMask) {
                lc::Var<TerrainHdrOut> result;
                result.Color = ShadeTerrainPixel(
                    in, params, atlas, sky, clouds, cloudsDepth, waterMask, cutout, true, atlasFilter);
                result.Reactive = cutout ? 1.f : 0.f;
                return result;
            };
    return detail::CompileLuisaRasterKernel<TerrainForwardSignature>(target, vs, ps, out, error);
}

template <bool Cutout, bool Hdr, uint32_t FilterMode>
bool CompileTerrainVariant(const LuisaTargetConfig& target, LuisaCompiledArtifact& out, std::string& error) {
    return CompileTerrainForward(target, Cutout, Hdr, FilterMode, out, error);
}

template <bool Cutout, bool Hdr>
LuisaRasterShaderDesc<TerrainForwardSignature> SelectForwardVariant(
    const std::array<std::string_view, 4>& ids,
    uint32_t filterMode) noexcept {
    switch (filterMode) {
        case 0u: return {ids[0], &CompileTerrainVariant<Cutout, Hdr, 0u>};
        case 1u: return {ids[1], &CompileTerrainVariant<Cutout, Hdr, 1u>};
        case 2u: return {ids[2], &CompileTerrainVariant<Cutout, Hdr, 2u>};
        default: return {ids[3], &CompileTerrainVariant<Cutout, Hdr, 3u>};
    }
}

}  // namespace

LuisaRasterShaderDesc<RigidDepthSignature> RigidDepthShaderDesc() noexcept {
    return {"luciora:terrain/rigid_depth", &CompileRigidDepth};
}

LuisaRasterShaderDesc<TerrainDepthSignature> TerrainDepthShaderDesc() noexcept {
    return {"luciora:terrain/packed_depth", &CompileTerrainDepth};
}

LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSolidShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/packed/point",
        "luciora:terrain/packed/linear_point",
        "luciora:terrain/packed/linear_linear",
        "luciora:terrain/packed/aniso"};
    return SelectForwardVariant<false, false>(kIds, filterMode);
}

LuisaRasterShaderDesc<TerrainForwardSignature> TerrainCutoutShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/packed_cutout/point",
        "luciora:terrain/packed_cutout/linear_point",
        "luciora:terrain/packed_cutout/linear_linear",
        "luciora:terrain/packed_cutout/aniso"};
    return SelectForwardVariant<true, false>(kIds, filterMode);
}

LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSolidHdrShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/packed_hdr/point",
        "luciora:terrain/packed_hdr/linear_point",
        "luciora:terrain/packed_hdr/linear_linear",
        "luciora:terrain/packed_hdr/aniso"};
    return SelectForwardVariant<false, true>(kIds, filterMode);
}

LuisaRasterShaderDesc<TerrainForwardSignature> TerrainCutoutHdrShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/packed_cutout_hdr/point",
        "luciora:terrain/packed_cutout_hdr/linear_point",
        "luciora:terrain/packed_cutout_hdr/linear_linear",
        "luciora:terrain/packed_cutout_hdr/aniso"};
    return SelectForwardVariant<true, true>(kIds, filterMode);
}

LuisaRasterShaderDesc<TerrainForwardSignature> TerrainTranslucentShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/packed_translucent/point",
        "luciora:terrain/packed_translucent/linear_point",
        "luciora:terrain/packed_translucent/linear_linear",
        "luciora:terrain/packed_translucent/aniso"};
    return SelectForwardVariant<true, false>(kIds, filterMode);
}

LuisaRasterShaderDesc<TerrainForwardSignature> TerrainTranslucentHdrShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/packed_translucent_hdr/point",
        "luciora:terrain/packed_translucent_hdr/linear_point",
        "luciora:terrain/packed_translucent_hdr/linear_linear",
        "luciora:terrain/packed_translucent_hdr/aniso"};
    return SelectForwardVariant<true, true>(kIds, filterMode);
}

}  // namespace luciora::compiler
