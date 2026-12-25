#include <luciora/shader/builtin_terrain_shaders.h>

#include "builtin_shader_common.h"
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

LUISA_STRUCT(luciora::compiler::TerrainVertexParameters,
             Projection, Rotation, Camera, ExtendedColor, Fraction, Pad){};
LUISA_STRUCT(luciora::compiler::TerrainPixelParameters,
             Color, Fog, Pixel, Cutoff, Features, UseRgss, Pad){};
LUISA_STRUCT(luciora::compiler::TerrainVertexIn, Origin, Visibility, Offsets, VertexId){};
LUISA_STRUCT(luciora::compiler::TerrainDepthVertexIn, Origin, Offsets, VertexId){};
LUISA_STRUCT(luciora::compiler::RigidDepthVertexIn, Position, Col0, Col1, Col2, Col3){};
LUISA_STRUCT(luciora::compiler::TerrainVarying, Position, Color, Uv, Fog, Visibility){};
LUISA_STRUCT(luciora::compiler::TerrainHdrOut, Color, Reactive){};

namespace luciora::compiler {
namespace {

using namespace luisa::compute;  // NOLINT(google-build-using-namespace)

Float UnpackByte(const Expr<uint32_t>& value, uint32_t lane) {
    return cast<float>((value >> (8u * lane)) & 255u);
}

Float4 UnpackWord4(const Expr<uint32_t>& word) {
    return make_float4(UnpackByte(word, 0), UnpackByte(word, 1), UnpackByte(word, 2), UnpackByte(word, 3));
}

SamplerFilter ResolveAtlasFilter(uint32_t filterMode, bool supportsAniso) noexcept {
    switch (filterMode) {
        case 0u: return SamplerFilter::POINT;
        case 1u: return SamplerFilter::LINEAR_POINT;
        case 2u: return SamplerFilter::LINEAR_LINEAR;
        default: return supportsAniso ? SamplerFilter::ANISOTROPIC : SamplerFilter::LINEAR_LINEAR;
    }
}

Var<TerrainVarying> ShadeTerrainVertex(const Var<TerrainVertexIn>& in,
                                       const Var<TerrainVertexParameters>& params,
                                       const BufferVar<uint4>& heap,
                                       const ImageVar<float>& lightmap,
                                       bool d3d) {
    auto loadMat4 = MakeLoadMat4Callable();
    $uint corner = in.VertexId & 3u;
    $uint face = in.Offsets.x + (in.VertexId >> 2u) * 2u;
    $uint4 a = heap.read(face);
    $uint4 b = heap.read(face + 1u);
    $uint address = in.Offsets.y + b.y * 8u + corner * 2u;
    $uint4 p = heap.read(address);
    $uint4 t = heap.read(address + 1u);

    $float3 localPos = make_float3(
        (UnpackByte(a.x, 0) - 7.f) / 15.f + as<float>(p.x),
        (UnpackByte(a.x, 1) - 7.f) / 15.f + as<float>(p.y),
        (UnpackByte(a.x, 2) - 7.f) / 15.f + as<float>(p.z));
    $float3 relPos = make_float3(
        (localPos.x + cast<float>(in.Origin.x - params.Camera[0])) - params.Fraction[0],
        (localPos.y + cast<float>(in.Origin.y - params.Camera[1])) - params.Fraction[1],
        (localPos.z + cast<float>(in.Origin.z - params.Camera[2])) - params.Fraction[2]);
    $float4x4 rotation = loadMat4(params.Rotation);
    $float4x4 projection = loadMat4(params.Projection);
    $float4 clip = projection * (rotation * make_float4(relPos, 1.f));
    if (d3d) clip.y = -clip.y;

    $float brightness = select(
                            select(UnpackByte(a.z, 3), UnpackByte(a.z, 2), corner == 2u),
                            select(UnpackByte(a.z, 1), UnpackByte(a.z, 0), corner == 0u),
                            corner < 2u) /
                        255.f;
    $bool extended = params.ExtendedColor != 0u;
    $float4 baseColor = make_float4(
        UnpackByte(a.y, 1) / 255.f * brightness,
        UnpackByte(a.y, 2) / 255.f * brightness,
        UnpackByte(a.y, 3) / 255.f * brightness,
        select(1.f, UnpackByte(a.y, 0) / 255.f, extended));
    $float4 tint = UnpackWord4(t.y) / 255.f;
    $float4 color = baseColor * select(make_float4(1.f), tint, extended);

    $uint packed = select(b.x, a.w, corner < 2u) >> ((corner & 1u) * 16u);
    $float2 lightUv = make_float2(
        clamp(UnpackByte(packed, 0) / 255.f + 0.03125f, 0.03125f, 0.96875f),
        clamp(UnpackByte(packed, 1) / 255.f + 0.03125f, 0.03125f, 0.96875f));
    $float4 lighting = lightmap.sample(lightUv, 0.f, SamplerFilter::LINEAR_POINT, SamplerAddress::EDGE);
    $float xz = relPos.x * relPos.x + relPos.z * relPos.z;
    $float distance = sqrt(xz + relPos.y * relPos.y);
    Var<TerrainVarying> out;
    out.Position = clip;
    out.Color = color * lighting;
    out.Uv = make_float2(as<float>(p.w), as<float>(t.x));
    out.Fog = make_float2(distance, max(sqrt(xz), abs(relPos.y)));
    out.Visibility = 1.f + (in.Visibility - 1.f) * saturate((distance - 16.f) / 16.f);
    return out;
}

Float4 ShadeTerrainPixel(const Var<TerrainVarying>& in,
                         const Var<TerrainPixelParameters>& params,
                         const ImageVar<float>& atlas,
                         const ImageVar<float>& sky,
                         const ImageVar<float>& clouds,
                         const ImageVar<float>& cloudsDepth,
                         const ImageVar<float>& waterMask,
                         bool cutout,
                         bool linear,
                         SamplerFilter atlasFilter) {
    auto decodeSrgb = MakeDecodeSrgbCallable();
    auto smooth = Callable{[](const Float& t) noexcept {
        $float x = saturate(t);
        return x * x * (3.f - 2.f * x);
    }};

    $float2 pixel = make_float2(params.Pixel[0], params.Pixel[1]);
    $float2 dx = ddx(in.Uv);
    $float2 dy = ddy(in.Uv);
    $float2 size = max(sqrt(dx * dx + dy * dy), make_float2(1e-12f));
    $float2 texel = in.Uv / pixel;
    $float2 center = round(texel) - 0.5f;
    $float2 delta = saturate((texel - center - 0.5f) * pixel / size + 0.5f);
    $float2 coord = (center + delta) * pixel;

    $float fog0 = saturate((in.Fog.x - params.Fog[0]) / max(0.00001f, params.Fog[1] - params.Fog[0]));
    $float fog1 = saturate((in.Fog.y - params.Fog[2]) / max(0.00001f, params.Fog[3] - params.Fog[2]));

    $float4 color = atlas.sample(coord, dx, dy, atlasFilter, SamplerAddress::EDGE);
    $if(params.UseRgss == 1u) {
        $float minPixel = min(pixel.x, pixel.y);
        $float blend = smooth(max(size.x, size.y) / minPixel - 1.f);
        $float du = sqrt(dx.x * dx.x + dx.y * dx.y);
        $float dv = sqrt(dy.x * dy.x + dy.y * dy.y);
        $float level = log2(max(1.f, sqrt(du * dv) / minPixel));
        $float low = floor(level);
        constexpr float kOffsets[][2] = {{.125f, .375f}, {-.125f, -.375f}, {.375f, -.125f}, {-.375f, .125f}};
        $float4 sum = make_float4(0.f);
        for (const auto& offset : kOffsets) {
            $float2 sampleUv = in.Uv + make_float2(offset[0], offset[1]) * pixel;
            $float4 a = atlas.sample(sampleUv, low, atlasFilter, SamplerAddress::EDGE);
            $float4 b = atlas.sample(sampleUv, low + 1.f, atlasFilter, SamplerAddress::EDGE);
            sum += lerp(a, b, level - low);
        }
        color = lerp(color, sum * 0.25f, blend);
    };
    color *= in.Color;
    if (cutout) {
        $if(color.w < params.Cutoff) {
            raster_discard();
        };
    }

    $uint features = params.Features;
    $uint px = cast<uint32_t>(in.Position.x);
    $uint py = cast<uint32_t>(in.Position.y);
    $float pz = in.Position.z;
    $if((features & 8u) != 0u) {
        $if(pz <= waterMask.read(make_uint2(px, py)).x) {
            raster_discard();
        };
    };

    $float fogValue = max(fog0, fog1);
    $float backgroundFog = max(smooth((fog0 - 0.9f) * 10.f), fog1);
    $float3 fogColor = make_float3(params.Color[0], params.Color[1], params.Color[2]);
    $float3 background = fogColor;
    $if(((features & 1u) != 0u) & ((backgroundFog > 0.f) | (in.Visibility < 1.f))) {
        background = sky.read(make_uint2(px, py)).xyz();
        $if((features & 6u) == 6u) {
            $float4 cloud = clouds.read(make_uint2(px, py));
            $float alpha = cloud.w;
            $float depth = cloudsDepth.read(make_uint2(px, py)).x;
            $float behind = select(0.f, alpha, pz >= depth);
            $float3 straight = cloud.xyz() / select(1.f, alpha, alpha > 0.f);
            background = lerp(background, straight, behind);
        };
    };

    $float3 target = lerp(fogColor, background, backgroundFog);
    $float3 value = lerp(background, lerp(color.xyz(), target, fogValue), in.Visibility);
    if (linear) {
        return make_float4(decodeSrgb(value.x), decodeSrgb(value.y), decodeSrgb(value.z), color.w);
    }
    return make_float4(value.x, value.y, value.z, color.w);
}

bool CompileRigidDepth(const LuisaTargetConfig& target, LuisaCompiledArtifact& out, std::string& error) {
    RasterStageKernel<float4(RigidDepthVertexIn, TerrainVertexParameters)> vs =
        [d3d = target.D3D12](const Var<RigidDepthVertexIn>& in, const Var<TerrainVertexParameters>& params) {
            auto loadMat4 = MakeLoadMat4Callable();
            $float4x4 model = make_float4x4(in.Col0, in.Col1, in.Col2, in.Col3);
            $float4 pos = model * make_float4(in.Position, 1.f);
            $float4x4 rotation = loadMat4(params.Rotation);
            $float4x4 projection = loadMat4(params.Projection);
            $float4 clip = projection * (rotation * pos);
            if (d3d) clip.y = -clip.y;
            return clip;
        };
    RasterStageKernel<void(float4)> ps = [](const Var<float4>&) {};
    return detail::CompileLuisaRasterKernel<RigidDepthSignature>(target, vs, ps, out, error);
}

bool CompileTerrainDepth(const LuisaTargetConfig& target, LuisaCompiledArtifact& out, std::string& error) {
    RasterStageKernel<float4(TerrainDepthVertexIn, TerrainVertexParameters, Buffer<uint4>)> vs =
        [d3d = target.D3D12](const Var<TerrainDepthVertexIn>& in,
                             const Var<TerrainVertexParameters>& params,
                             BufferVar<uint4> heap) {
            auto loadMat4 = MakeLoadMat4Callable();
            $uint corner = in.VertexId & 3u;
            $uint face = in.Offsets.x + (in.VertexId >> 2u) * 2u;
            $uint4 a = heap.read(face);
            $uint4 b = heap.read(face + 1u);
            $uint address = in.Offsets.y + b.y * 8u + corner * 2u;
            $uint4 p = heap.read(address);
            $float3 relPos = make_float3(
                (UnpackByte(a.x, 0) - 7.f) / 15.f + as<float>(p.x) +
                    cast<float>(in.Origin.x - params.Camera[0]) - params.Fraction[0],
                (UnpackByte(a.x, 1) - 7.f) / 15.f + as<float>(p.y) +
                    cast<float>(in.Origin.y - params.Camera[1]) - params.Fraction[1],
                (UnpackByte(a.x, 2) - 7.f) / 15.f + as<float>(p.z) +
                    cast<float>(in.Origin.z - params.Camera[2]) - params.Fraction[2]);
            $float4x4 rotation = loadMat4(params.Rotation);
            $float4x4 projection = loadMat4(params.Projection);
            $float4 clip = projection * (rotation * make_float4(relPos, 1.f));
            if (d3d) clip.y = -clip.y;
            return clip;
        };
    RasterStageKernel<void(float4)> ps = [](const Var<float4>&) {};
    return detail::CompileLuisaRasterKernel<TerrainDepthSignature>(target, vs, ps, out, error);
}

bool CompileTerrainForward(const LuisaTargetConfig& target,
                           bool cutout,
                           bool hdr,
                           uint32_t filterMode,
                           LuisaCompiledArtifact& out,
                           std::string& error) {
    const auto atlasFilter = ResolveAtlasFilter(filterMode, target.SamplerAnisotropy);
    RasterStageKernel<TerrainVarying(TerrainVertexIn, TerrainVertexParameters, Buffer<uint4>, Image<float>)> vs =
        [d3d = target.D3D12](const Var<TerrainVertexIn>& in,
                             const Var<TerrainVertexParameters>& params,
                             BufferVar<uint4> heap,
                             ImageVar<float> lightmap) {
            return ShadeTerrainVertex(in, params, heap, lightmap, d3d);
        };
    if (!hdr) {
        RasterStageKernel<float4(TerrainVarying, TerrainPixelParameters, Image<float>,
                                 Image<float>, Image<float>, Image<float>, Image<float>)>
            ps =
                [cutout, atlasFilter](const Var<TerrainVarying>& in,
                                      const Var<TerrainPixelParameters>& params,
                                      ImageVar<float> atlas,
                                      ImageVar<float> sky,
                                      ImageVar<float> clouds,
                                      ImageVar<float> cloudsDepth,
                                      ImageVar<float> waterMask) {
                    return ShadeTerrainPixel(in, params, atlas, sky, clouds, cloudsDepth, waterMask, cutout, false, atlasFilter);
                };
        return detail::CompileLuisaRasterKernel<TerrainForwardSignature>(target, vs, ps, out, error);
    }
    RasterStageKernel<TerrainHdrOut(TerrainVarying, TerrainPixelParameters, Image<float>,
                                    Image<float>, Image<float>, Image<float>, Image<float>)>
        ps =
            [cutout, atlasFilter](const Var<TerrainVarying>& in,
                                  const Var<TerrainPixelParameters>& params,
                                  ImageVar<float> atlas,
                                  ImageVar<float> sky,
                                  ImageVar<float> clouds,
                                  ImageVar<float> cloudsDepth,
                                  ImageVar<float> waterMask) {
                Var<TerrainHdrOut> result;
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
