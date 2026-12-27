#include "shader/builtin_terrain_shaders.h"

#include "builtin_shader_common.h"
#include "compiler/luisa_dsl_compile.h"

#include <array>

namespace luciora::shaders {
namespace {

luisa::compute::Attribute SemanticAttr(const char* name) {
    return luisa::compute::Attribute{name, ""};
}

struct TerrainVertexIn {
    luisa::int3 Origin;
    float Visibility;
    luisa::uint3 Offsets;
    uint32_t VertexId;
    [[nodiscard]] static auto luisa_compute_member_attributes() {
        return std::array{SemanticAttr("position"), SemanticAttr("normal"),
                          SemanticAttr("tangent"), SemanticAttr("vertex_id")};
    }
};

struct TerrainDepthVertexIn {
    luisa::int3 Origin;
    luisa::uint3 Offsets;
    uint32_t VertexId;
    [[nodiscard]] static auto luisa_compute_member_attributes() {
        return std::array{SemanticAttr("position"), SemanticAttr("tangent"),
                          SemanticAttr("vertex_id")};
    }
};

struct TerrainCutoutDepthVarying {
    luisa::float4 Position;
    luisa::float2 Uv;
    float Alpha;
    LUISA_RASTER_VARYING_INTERPOLATION(CENTER_PERSPECTIVE, CENTER_PERSPECTIVE)
};

struct RigidDepthVertexIn {
    luisa::float3 Position;
    luisa::float4 Col0;
    luisa::float4 Col1;
    luisa::float4 Col2;
    luisa::float4 Col3;
    [[nodiscard]] static auto luisa_compute_member_attributes() {
        return std::array{SemanticAttr("position"), SemanticAttr("normal"),
                          SemanticAttr("tangent"), SemanticAttr("color"),
                          SemanticAttr("uv0")};
    }
};

}  // namespace
}  // namespace luciora::shaders

LUISA_STRUCT(luciora::shaders::TerrainVertexIn, Origin, Visibility, Offsets, VertexId){};
LUISA_STRUCT(luciora::shaders::TerrainDepthVertexIn, Origin, Offsets, VertexId){};
LUISA_STRUCT(luciora::shaders::TerrainCutoutDepthVarying, Position, Uv, Alpha){};
LUISA_STRUCT(luciora::shaders::RigidDepthVertexIn, Position, Col0, Col1, Col2, Col3){};

namespace luciora::shaders {
namespace {

using namespace luisa::compute;  // NOLINT(google-build-using-namespace)

Float UnpackByte(const Expr<uint32_t>& value, uint32_t lane) {
    return cast<float>((value >> (8u * lane)) & 255u);
}

Float4 UnpackWord4(const Expr<uint32_t>& word) {
    return make_float4(UnpackByte(word, 0), UnpackByte(word, 1), UnpackByte(word, 2), UnpackByte(word, 3));
}

template <class ReadWord>
Var<TerrainVarying> ShadeTerrainVertex(const Var<TerrainVertexIn>& in,
                                       const Var<TerrainVertexParameters>& params,
                                       ReadWord&& readWord,
                                       const ImageVar<float>& lightmap,
                                       bool d3d) {
    auto loadMat4 = MakeLoadMat4Callable();
    $uint corner = in.VertexId & 3u;
    $uint face = in.Offsets.x + (in.VertexId >> 2u) * 2u;
    $uint4 a = readWord(face);
    $uint4 b = readWord(face + 1u);
    $uint address = in.Offsets.y + b.y * 8u + corner * 2u;
    $uint4 p = readWord(address);
    $uint4 t = readWord(address + 1u);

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

template <class ReadWord>
Var<TerrainVarying> ShadeVanillaSlimVertex(const Var<TerrainVertexIn>& in,
                                           const Var<TerrainVertexParameters>& params,
                                           ReadWord&& readWord,
                                           const ImageVar<float>& lightmap,
                                           bool d3d) {
    auto loadMat4 = MakeLoadMat4Callable();
    $uint corner = in.VertexId & 3u;
    $uint quadBase = in.Offsets.x + (in.VertexId >> 2u) * 5u;
    $uint4 v = readWord(quadBase + corner);
    $uint4 colors = readWord(quadBase + 4u);

    $float3 localPos = make_float3(
        cast<float>(v.x & 65535u) * (1.f / 2048.f) - 8.f,
        cast<float>(v.x >> 16u) * (1.f / 2048.f) - 8.f,
        cast<float>(v.y & 65535u) * (1.f / 2048.f) - 8.f);
    $float3 relPos = make_float3(
        (localPos.x + cast<float>(in.Origin.x - params.Camera[0])) - params.Fraction[0],
        (localPos.y + cast<float>(in.Origin.y - params.Camera[1])) - params.Fraction[1],
        (localPos.z + cast<float>(in.Origin.z - params.Camera[2])) - params.Fraction[2]);
    $float4x4 rotation = loadMat4(params.Rotation);
    $float4x4 projection = loadMat4(params.Projection);
    $float4 clip = projection * (rotation * make_float4(relPos, 1.f));
    if (d3d) clip.y = -clip.y;

    $uint packedColor = select(
        select(colors.w, colors.z, corner == 2u),
        select(colors.y, colors.x, corner == 0u),
        corner < 2u);
    $float4 color = UnpackWord4(packedColor) / 255.f;

    $uint light = v.y >> 16u;
    $float2 lightUv = make_float2(
        clamp(UnpackByte(light, 0) / 255.f + 0.03125f, 0.03125f, 0.96875f),
        clamp(UnpackByte(light, 1) / 255.f + 0.03125f, 0.03125f, 0.96875f));
    $float4 lighting = lightmap.sample(lightUv, 0.f, SamplerFilter::LINEAR_POINT, SamplerAddress::EDGE);
    $float xz = relPos.x * relPos.x + relPos.z * relPos.z;
    $float distance = sqrt(xz + relPos.y * relPos.y);
    Var<TerrainVarying> out;
    out.Position = clip;
    out.Color = color * lighting;
    out.Uv = make_float2(as<float>(v.z), as<float>(v.w));
    out.Fog = make_float2(distance, max(sqrt(xz), abs(relPos.y)));
    out.Visibility = 1.f + (in.Visibility - 1.f) * saturate((distance - 16.f) / 16.f);
    return out;
}

bool CompileRigidDepth(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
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
    return compiler::CompileLuisaRasterKernel<RigidDepthSignature>(target, vs, ps, out, error);
}

template <class ReadWord>
Float4 ShadeTerrainDepthVertex(const Var<TerrainDepthVertexIn>& in,
                               const Var<TerrainVertexParameters>& params,
                               ReadWord&& readWord,
                               bool slim,
                               bool d3d) {
    auto loadMat4 = MakeLoadMat4Callable();
    $uint corner = in.VertexId & 3u;
    $float3 localPos = make_float3(0.f);
    if (slim) {
        $uint quadBase = in.Offsets.x + (in.VertexId >> 2u) * 5u;
        $uint4 v = readWord(quadBase + corner);
        localPos = make_float3(
            cast<float>(v.x & 65535u) * (1.f / 2048.f) - 8.f,
            cast<float>(v.x >> 16u) * (1.f / 2048.f) - 8.f,
            cast<float>(v.y & 65535u) * (1.f / 2048.f) - 8.f);
    } else {
        $uint face = in.Offsets.x + (in.VertexId >> 2u) * 2u;
        $uint4 a = readWord(face);
        $uint4 b = readWord(face + 1u);
        $uint address = in.Offsets.y + b.y * 8u + corner * 2u;
        $uint4 p = readWord(address);
        localPos = make_float3(
            (UnpackByte(a.x, 0) - 7.f) / 15.f + as<float>(p.x),
            (UnpackByte(a.x, 1) - 7.f) / 15.f + as<float>(p.y),
            (UnpackByte(a.x, 2) - 7.f) / 15.f + as<float>(p.z));
    }
    $float3 relPos = make_float3(
        localPos.x + cast<float>(in.Origin.x - params.Camera[0]) - params.Fraction[0],
        localPos.y + cast<float>(in.Origin.y - params.Camera[1]) - params.Fraction[1],
        localPos.z + cast<float>(in.Origin.z - params.Camera[2]) - params.Fraction[2]);
    $float4x4 rotation = loadMat4(params.Rotation);
    $float4x4 projection = loadMat4(params.Projection);
    $float4 clip = projection * (rotation * make_float4(relPos, 1.f));
    if (d3d) clip.y = -clip.y;
    return clip;
}

bool CompileTerrainDepth(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    RasterStageKernel<float4(TerrainDepthVertexIn, TerrainVertexParameters, Buffer<uint4>)> vs =
        [d3d = target.D3D12](const Var<TerrainDepthVertexIn>& in,
                             const Var<TerrainVertexParameters>& params,
                             BufferVar<uint4> heap) {
            return ShadeTerrainDepthVertex(in, params, [&](const Expr<uint32_t>& idx) { return heap.read(idx); }, false, d3d);
        };
    RasterStageKernel<void(float4)> ps = [](const Var<float4>&) {};
    return compiler::CompileLuisaRasterKernel<TerrainDepthSignature>(target, vs, ps, out, error);
}

bool CompileTerrainSlimDepth(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    RasterStageKernel<float4(TerrainDepthVertexIn, TerrainVertexParameters, Buffer<uint4>)> vs =
        [d3d = target.D3D12](const Var<TerrainDepthVertexIn>& in,
                             const Var<TerrainVertexParameters>& params,
                             BufferVar<uint4> heap) {
            return ShadeTerrainDepthVertex(in, params, [&](const Expr<uint32_t>& idx) { return heap.read(idx); }, true, d3d);
        };
    RasterStageKernel<void(float4)> ps = [](const Var<float4>&) {};
    return compiler::CompileLuisaRasterKernel<TerrainDepthSignature>(target, vs, ps, out, error);
}

template <class ReadWord>
Var<TerrainCutoutDepthVarying> ShadeTerrainCutoutDepthVertex(const Var<TerrainDepthVertexIn>& in,
                                                             const Var<TerrainVertexParameters>& params,
                                                             ReadWord&& readWord,
                                                             bool slim,
                                                             bool d3d) {
    auto loadMat4 = MakeLoadMat4Callable();
    $uint corner = in.VertexId & 3u;
    $float3 localPos = make_float3(0.f);
    $float2 uv = make_float2(0.f);
    $float alpha = 1.f;
    if (slim) {
        $uint quadBase = in.Offsets.x + (in.VertexId >> 2u) * 5u;
        $uint4 v = readWord(quadBase + corner);
        $uint4 colors = readWord(quadBase + 4u);
        localPos = make_float3(
            cast<float>(v.x & 65535u) * (1.f / 2048.f) - 8.f,
            cast<float>(v.x >> 16u) * (1.f / 2048.f) - 8.f,
            cast<float>(v.y & 65535u) * (1.f / 2048.f) - 8.f);
        uv = make_float2(as<float>(v.z), as<float>(v.w));
        $uint packedColor = select(
            select(colors.w, colors.z, corner == 2u),
            select(colors.y, colors.x, corner == 0u),
            corner < 2u);
        alpha = UnpackByte(packedColor, 3u) / 255.f;
    } else {
        $uint face = in.Offsets.x + (in.VertexId >> 2u) * 2u;
        $uint4 a = readWord(face);
        $uint4 b = readWord(face + 1u);
        $uint address = in.Offsets.y + b.y * 8u + corner * 2u;
        $uint4 p = readWord(address);
        $uint4 t = readWord(address + 1u);
        localPos = make_float3(
            (UnpackByte(a.x, 0) - 7.f) / 15.f + as<float>(p.x),
            (UnpackByte(a.x, 1) - 7.f) / 15.f + as<float>(p.y),
            (UnpackByte(a.x, 2) - 7.f) / 15.f + as<float>(p.z));
        uv = make_float2(as<float>(p.w), as<float>(t.x));
        $bool extended = params.ExtendedColor != 0u;
        $float baseA = UnpackByte(a.y, 0u) / 255.f;
        $float tintA = UnpackByte(t.y, 3u) / 255.f;
        alpha = select(1.f, baseA * tintA, extended);
    }
    $float3 relPos = make_float3(
        localPos.x + cast<float>(in.Origin.x - params.Camera[0]) - params.Fraction[0],
        localPos.y + cast<float>(in.Origin.y - params.Camera[1]) - params.Fraction[1],
        localPos.z + cast<float>(in.Origin.z - params.Camera[2]) - params.Fraction[2]);
    $float4x4 rotation = loadMat4(params.Rotation);
    $float4x4 projection = loadMat4(params.Projection);
    $float4 clip = projection * (rotation * make_float4(relPos, 1.f));
    if (d3d) clip.y = -clip.y;
    Var<TerrainCutoutDepthVarying> out;
    out.Position = clip;
    out.Uv = uv;
    out.Alpha = alpha;
    return out;
}

bool CompileTerrainCutoutDepth(const compiler::LuisaTargetConfig& target,
                               bool slim,
                               uint32_t filterMode,
                               compiler::LuisaCompiledArtifact& out,
                               std::string& error) {
    const auto atlasFilter = ResolveAtlasFilter(filterMode, target.SamplerAnisotropy);
    RasterStageKernel<TerrainCutoutDepthVarying(TerrainDepthVertexIn, TerrainVertexParameters, Buffer<uint4>)> vs =
        [d3d = target.D3D12, slim](const Var<TerrainDepthVertexIn>& in,
                                   const Var<TerrainVertexParameters>& params,
                                   BufferVar<uint4> heap) {
            return ShadeTerrainCutoutDepthVertex(in, params, [&](const Expr<uint32_t>& idx) { return heap.read(idx); }, slim, d3d);
        };
    RasterStageKernel<void(TerrainCutoutDepthVarying, TerrainPixelParameters, Image<float>)> ps =
        [atlasFilter](const Var<TerrainCutoutDepthVarying>& in,
                      const Var<TerrainPixelParameters>& params,
                      ImageVar<float> atlas) {
            $float2 pixel = make_float2(params.Pixel[0], params.Pixel[1]);
            $float2 dx = ddx(in.Uv);
            $float2 dy = ddy(in.Uv);
            $float alpha = SampleTerrainAtlasRgss(atlas, in.Uv, dx, dy, pixel, params.UseRgss, atlasFilter).w * in.Alpha;
            $if(alpha < params.Cutoff) {
                raster_discard();
            };
        };
    return compiler::CompileLuisaRasterKernel<TerrainCutoutDepthSignature>(target, vs, ps, out, error);
}

bool CompileTerrainBindlessCutoutDepth(const compiler::LuisaTargetConfig& target,
                                       bool slim,
                                       uint32_t filterMode,
                                       compiler::LuisaCompiledArtifact& out,
                                       std::string& error) {
    const auto atlasFilter = ResolveAtlasFilter(filterMode, target.SamplerAnisotropy);
    RasterStageKernel<TerrainCutoutDepthVarying(TerrainDepthVertexIn, TerrainVertexParameters, BindlessArray)> vs =
        [d3d = target.D3D12, slim](const Var<TerrainDepthVertexIn>& in,
                                   const Var<TerrainVertexParameters>& params,
                                   BindlessVar pages) {
            auto page = pages.buffer<uint4>(in.Offsets.z);
            return ShadeTerrainCutoutDepthVertex(in, params, [&](const Expr<uint32_t>& idx) { return page.read(idx); }, slim, d3d);
        };
    RasterStageKernel<void(TerrainCutoutDepthVarying, TerrainPixelParameters, Image<float>)> ps =
        [atlasFilter](const Var<TerrainCutoutDepthVarying>& in,
                      const Var<TerrainPixelParameters>& params,
                      ImageVar<float> atlas) {
            $float2 pixel = make_float2(params.Pixel[0], params.Pixel[1]);
            $float2 dx = ddx(in.Uv);
            $float2 dy = ddy(in.Uv);
            $float alpha = SampleTerrainAtlasRgss(atlas, in.Uv, dx, dy, pixel, params.UseRgss, atlasFilter).w * in.Alpha;
            $if(alpha < params.Cutoff) {
                raster_discard();
            };
        };
    return compiler::CompileLuisaRasterKernel<TerrainBindlessCutoutDepthSignature>(target, vs, ps, out, error);
}

bool CompileTerrainBindlessDepth(const compiler::LuisaTargetConfig& target, bool slim, compiler::LuisaCompiledArtifact& out, std::string& error) {
    RasterStageKernel<float4(TerrainDepthVertexIn, TerrainVertexParameters, BindlessArray)> vs =
        [d3d = target.D3D12, slim](const Var<TerrainDepthVertexIn>& in,
                                   const Var<TerrainVertexParameters>& params,
                                   BindlessVar pages) {
            auto page = pages.buffer<uint4>(in.Offsets.z);
            return ShadeTerrainDepthVertex(in, params, [&](const Expr<uint32_t>& idx) { return page.read(idx); }, slim, d3d);
        };
    RasterStageKernel<void(float4)> ps = [](const Var<float4>&) {};
    return compiler::CompileLuisaRasterKernel<TerrainBindlessDepthSignature>(target, vs, ps, out, error);
}

bool CompileTerrainForward(const compiler::LuisaTargetConfig& target,
                           bool slim,
                           bool cutout,
                           bool hdr,
                           uint32_t filterMode,
                           compiler::LuisaCompiledArtifact& out,
                           std::string& error) {
    const auto atlasFilter = ResolveAtlasFilter(filterMode, target.SamplerAnisotropy);
    RasterStageKernel<TerrainVarying(TerrainVertexIn, TerrainVertexParameters, Buffer<uint4>, Image<float>)> vs =
        [d3d = target.D3D12, slim](const Var<TerrainVertexIn>& in,
                                   const Var<TerrainVertexParameters>& params,
                                   BufferVar<uint4> heap,
                                   ImageVar<float> lightmap) {
            auto readWord = [&](const Expr<uint32_t>& idx) { return heap.read(idx); };
            return slim ? ShadeVanillaSlimVertex(in, params, readWord, lightmap, d3d)
                        : ShadeTerrainVertex(in, params, readWord, lightmap, d3d);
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
        return compiler::CompileLuisaRasterKernel<TerrainForwardSignature>(target, vs, ps, out, error);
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
    return compiler::CompileLuisaRasterKernel<TerrainForwardSignature>(target, vs, ps, out, error);
}

bool CompileTerrainBindlessForward(const compiler::LuisaTargetConfig& target,
                                   bool slim,
                                   bool cutout,
                                   bool hdr,
                                   uint32_t filterMode,
                                   compiler::LuisaCompiledArtifact& out,
                                   std::string& error) {
    const auto atlasFilter = ResolveAtlasFilter(filterMode, target.SamplerAnisotropy);
    RasterStageKernel<TerrainVarying(TerrainVertexIn, TerrainVertexParameters, BindlessArray, Image<float>)> vs =
        [d3d = target.D3D12, slim](const Var<TerrainVertexIn>& in,
                                   const Var<TerrainVertexParameters>& params,
                                   BindlessVar pages,
                                   ImageVar<float> lightmap) {
            auto page = pages.buffer<uint4>(in.Offsets.z);
            auto readWord = [&](const Expr<uint32_t>& idx) { return page.read(idx); };
            return slim ? ShadeVanillaSlimVertex(in, params, readWord, lightmap, d3d)
                        : ShadeTerrainVertex(in, params, readWord, lightmap, d3d);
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
        return compiler::CompileLuisaRasterKernel<TerrainBindlessForwardSignature>(target, vs, ps, out, error);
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
    return compiler::CompileLuisaRasterKernel<TerrainBindlessForwardSignature>(target, vs, ps, out, error);
}

template <bool Slim, bool Cutout, bool Hdr, uint32_t FilterMode>
bool CompileTerrainVariant(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    return CompileTerrainForward(target, Slim, Cutout, Hdr, FilterMode, out, error);
}

template <bool Slim, bool Cutout, bool Hdr, uint32_t FilterMode>
bool CompileTerrainBindlessVariant(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    return CompileTerrainBindlessForward(target, Slim, Cutout, Hdr, FilterMode, out, error);
}

template <bool Slim>
bool CompileTerrainBindlessDepthVariant(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    return CompileTerrainBindlessDepth(target, Slim, out, error);
}

template <bool Slim, uint32_t FilterMode>
bool CompileTerrainCutoutDepthVariant(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    return CompileTerrainCutoutDepth(target, Slim, FilterMode, out, error);
}

template <bool Slim, uint32_t FilterMode>
bool CompileTerrainBindlessCutoutDepthVariant(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    return CompileTerrainBindlessCutoutDepth(target, Slim, FilterMode, out, error);
}

template <bool Slim>
compiler::LuisaRasterShaderDesc<TerrainCutoutDepthSignature> SelectCutoutDepthVariant(
    const std::array<std::string_view, 4>& ids,
    uint32_t filterMode) noexcept {
    switch (filterMode) {
        case 0u: return {ids[0], &CompileTerrainCutoutDepthVariant<Slim, 0u>};
        case 1u: return {ids[1], &CompileTerrainCutoutDepthVariant<Slim, 1u>};
        case 2u: return {ids[2], &CompileTerrainCutoutDepthVariant<Slim, 2u>};
        default: return {ids[3], &CompileTerrainCutoutDepthVariant<Slim, 3u>};
    }
}

template <bool Slim>
compiler::LuisaRasterShaderDesc<TerrainBindlessCutoutDepthSignature> SelectBindlessCutoutDepthVariant(
    const std::array<std::string_view, 4>& ids,
    uint32_t filterMode) noexcept {
    switch (filterMode) {
        case 0u: return {ids[0], &CompileTerrainBindlessCutoutDepthVariant<Slim, 0u>};
        case 1u: return {ids[1], &CompileTerrainBindlessCutoutDepthVariant<Slim, 1u>};
        case 2u: return {ids[2], &CompileTerrainBindlessCutoutDepthVariant<Slim, 2u>};
        default: return {ids[3], &CompileTerrainBindlessCutoutDepthVariant<Slim, 3u>};
    }
}

template <bool Slim, bool Cutout, bool Hdr>
compiler::LuisaRasterShaderDesc<TerrainForwardSignature> SelectForwardVariant(
    const std::array<std::string_view, 4>& ids,
    uint32_t filterMode) noexcept {
    switch (filterMode) {
        case 0u: return {ids[0], &CompileTerrainVariant<Slim, Cutout, Hdr, 0u>};
        case 1u: return {ids[1], &CompileTerrainVariant<Slim, Cutout, Hdr, 1u>};
        case 2u: return {ids[2], &CompileTerrainVariant<Slim, Cutout, Hdr, 2u>};
        default: return {ids[3], &CompileTerrainVariant<Slim, Cutout, Hdr, 3u>};
    }
}

template <bool Slim, bool Cutout, bool Hdr>
compiler::LuisaRasterShaderDesc<TerrainBindlessForwardSignature> SelectBindlessForwardVariant(
    const std::array<std::string_view, 4>& ids,
    uint32_t filterMode) noexcept {
    switch (filterMode) {
        case 0u: return {ids[0], &CompileTerrainBindlessVariant<Slim, Cutout, Hdr, 0u>};
        case 1u: return {ids[1], &CompileTerrainBindlessVariant<Slim, Cutout, Hdr, 1u>};
        case 2u: return {ids[2], &CompileTerrainBindlessVariant<Slim, Cutout, Hdr, 2u>};
        default: return {ids[3], &CompileTerrainBindlessVariant<Slim, Cutout, Hdr, 3u>};
    }
}

}  // namespace

compiler::LuisaRasterShaderDesc<RigidDepthSignature> RigidDepthShaderDesc() noexcept {
    return {"luciora:terrain/rigid_depth", &CompileRigidDepth};
}

compiler::LuisaRasterShaderDesc<TerrainDepthSignature> TerrainDepthShaderDesc() noexcept {
    return {"luciora:terrain/packed_depth", &CompileTerrainDepth};
}

compiler::LuisaRasterShaderDesc<TerrainCutoutDepthSignature> TerrainCutoutDepthShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/packed_cutout_depth/point",
        "luciora:terrain/packed_cutout_depth/linear_point",
        "luciora:terrain/packed_cutout_depth/linear_linear",
        "luciora:terrain/packed_cutout_depth/aniso"};
    return SelectCutoutDepthVariant<false>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSolidShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/packed/point",
        "luciora:terrain/packed/linear_point",
        "luciora:terrain/packed/linear_linear",
        "luciora:terrain/packed/aniso"};
    return SelectForwardVariant<false, false, false>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TerrainForwardSignature> TerrainCutoutShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/packed_cutout/point",
        "luciora:terrain/packed_cutout/linear_point",
        "luciora:terrain/packed_cutout/linear_linear",
        "luciora:terrain/packed_cutout/aniso"};
    return SelectForwardVariant<false, true, false>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSolidHdrShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/packed_hdr/point",
        "luciora:terrain/packed_hdr/linear_point",
        "luciora:terrain/packed_hdr/linear_linear",
        "luciora:terrain/packed_hdr/aniso"};
    return SelectForwardVariant<false, false, true>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TerrainForwardSignature> TerrainCutoutHdrShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/packed_cutout_hdr/point",
        "luciora:terrain/packed_cutout_hdr/linear_point",
        "luciora:terrain/packed_cutout_hdr/linear_linear",
        "luciora:terrain/packed_cutout_hdr/aniso"};
    return SelectForwardVariant<false, true, true>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TerrainForwardSignature> TerrainTranslucentShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/packed_translucent/point",
        "luciora:terrain/packed_translucent/linear_point",
        "luciora:terrain/packed_translucent/linear_linear",
        "luciora:terrain/packed_translucent/aniso"};
    return SelectForwardVariant<false, true, false>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TerrainForwardSignature> TerrainTranslucentHdrShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/packed_translucent_hdr/point",
        "luciora:terrain/packed_translucent_hdr/linear_point",
        "luciora:terrain/packed_translucent_hdr/linear_linear",
        "luciora:terrain/packed_translucent_hdr/aniso"};
    return SelectForwardVariant<false, true, true>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TerrainDepthSignature> TerrainSlimDepthShaderDesc() noexcept {
    return {"luciora:terrain/slim_depth", &CompileTerrainSlimDepth};
}

compiler::LuisaRasterShaderDesc<TerrainCutoutDepthSignature> TerrainSlimCutoutDepthShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/slim_cutout_depth/point",
        "luciora:terrain/slim_cutout_depth/linear_point",
        "luciora:terrain/slim_cutout_depth/linear_linear",
        "luciora:terrain/slim_cutout_depth/aniso"};
    return SelectCutoutDepthVariant<true>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSlimSolidShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/slim/point",
        "luciora:terrain/slim/linear_point",
        "luciora:terrain/slim/linear_linear",
        "luciora:terrain/slim/aniso"};
    return SelectForwardVariant<true, false, false>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSlimCutoutShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/slim_cutout/point",
        "luciora:terrain/slim_cutout/linear_point",
        "luciora:terrain/slim_cutout/linear_linear",
        "luciora:terrain/slim_cutout/aniso"};
    return SelectForwardVariant<true, true, false>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSlimSolidHdrShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/slim_hdr/point",
        "luciora:terrain/slim_hdr/linear_point",
        "luciora:terrain/slim_hdr/linear_linear",
        "luciora:terrain/slim_hdr/aniso"};
    return SelectForwardVariant<true, false, true>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSlimCutoutHdrShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/slim_cutout_hdr/point",
        "luciora:terrain/slim_cutout_hdr/linear_point",
        "luciora:terrain/slim_cutout_hdr/linear_linear",
        "luciora:terrain/slim_cutout_hdr/aniso"};
    return SelectForwardVariant<true, true, true>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSlimTranslucentShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/slim_translucent/point",
        "luciora:terrain/slim_translucent/linear_point",
        "luciora:terrain/slim_translucent/linear_linear",
        "luciora:terrain/slim_translucent/aniso"};
    return SelectForwardVariant<true, true, false>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSlimTranslucentHdrShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/slim_translucent_hdr/point",
        "luciora:terrain/slim_translucent_hdr/linear_point",
        "luciora:terrain/slim_translucent_hdr/linear_linear",
        "luciora:terrain/slim_translucent_hdr/aniso"};
    return SelectForwardVariant<true, true, true>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TerrainBindlessDepthSignature> TerrainBindlessDepthShaderDesc() noexcept {
    return {"luciora:terrain/packed_bindless_depth", &CompileTerrainBindlessDepthVariant<false>};
}

compiler::LuisaRasterShaderDesc<TerrainBindlessCutoutDepthSignature> TerrainBindlessCutoutDepthShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/packed_bindless_cutout_depth/point",
        "luciora:terrain/packed_bindless_cutout_depth/linear_point",
        "luciora:terrain/packed_bindless_cutout_depth/linear_linear",
        "luciora:terrain/packed_bindless_cutout_depth/aniso"};
    return SelectBindlessCutoutDepthVariant<false>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainBindlessSolidShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/packed_bindless/point",
        "luciora:terrain/packed_bindless/linear_point",
        "luciora:terrain/packed_bindless/linear_linear",
        "luciora:terrain/packed_bindless/aniso"};
    return SelectBindlessForwardVariant<false, false, false>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainBindlessCutoutShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/packed_bindless_cutout/point",
        "luciora:terrain/packed_bindless_cutout/linear_point",
        "luciora:terrain/packed_bindless_cutout/linear_linear",
        "luciora:terrain/packed_bindless_cutout/aniso"};
    return SelectBindlessForwardVariant<false, true, false>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainBindlessSolidHdrShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/packed_bindless_hdr/point",
        "luciora:terrain/packed_bindless_hdr/linear_point",
        "luciora:terrain/packed_bindless_hdr/linear_linear",
        "luciora:terrain/packed_bindless_hdr/aniso"};
    return SelectBindlessForwardVariant<false, false, true>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainBindlessCutoutHdrShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/packed_bindless_cutout_hdr/point",
        "luciora:terrain/packed_bindless_cutout_hdr/linear_point",
        "luciora:terrain/packed_bindless_cutout_hdr/linear_linear",
        "luciora:terrain/packed_bindless_cutout_hdr/aniso"};
    return SelectBindlessForwardVariant<false, true, true>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainBindlessTranslucentShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/packed_bindless_translucent/point",
        "luciora:terrain/packed_bindless_translucent/linear_point",
        "luciora:terrain/packed_bindless_translucent/linear_linear",
        "luciora:terrain/packed_bindless_translucent/aniso"};
    return SelectBindlessForwardVariant<false, true, false>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainBindlessTranslucentHdrShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/packed_bindless_translucent_hdr/point",
        "luciora:terrain/packed_bindless_translucent_hdr/linear_point",
        "luciora:terrain/packed_bindless_translucent_hdr/linear_linear",
        "luciora:terrain/packed_bindless_translucent_hdr/aniso"};
    return SelectBindlessForwardVariant<false, true, true>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TerrainBindlessDepthSignature> TerrainSlimBindlessDepthShaderDesc() noexcept {
    return {"luciora:terrain/slim_bindless_depth", &CompileTerrainBindlessDepthVariant<true>};
}

compiler::LuisaRasterShaderDesc<TerrainBindlessCutoutDepthSignature> TerrainSlimBindlessCutoutDepthShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/slim_bindless_cutout_depth/point",
        "luciora:terrain/slim_bindless_cutout_depth/linear_point",
        "luciora:terrain/slim_bindless_cutout_depth/linear_linear",
        "luciora:terrain/slim_bindless_cutout_depth/aniso"};
    return SelectBindlessCutoutDepthVariant<true>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainSlimBindlessSolidShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/slim_bindless/point",
        "luciora:terrain/slim_bindless/linear_point",
        "luciora:terrain/slim_bindless/linear_linear",
        "luciora:terrain/slim_bindless/aniso"};
    return SelectBindlessForwardVariant<true, false, false>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainSlimBindlessCutoutShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/slim_bindless_cutout/point",
        "luciora:terrain/slim_bindless_cutout/linear_point",
        "luciora:terrain/slim_bindless_cutout/linear_linear",
        "luciora:terrain/slim_bindless_cutout/aniso"};
    return SelectBindlessForwardVariant<true, true, false>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainSlimBindlessSolidHdrShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/slim_bindless_hdr/point",
        "luciora:terrain/slim_bindless_hdr/linear_point",
        "luciora:terrain/slim_bindless_hdr/linear_linear",
        "luciora:terrain/slim_bindless_hdr/aniso"};
    return SelectBindlessForwardVariant<true, false, true>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainSlimBindlessCutoutHdrShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/slim_bindless_cutout_hdr/point",
        "luciora:terrain/slim_bindless_cutout_hdr/linear_point",
        "luciora:terrain/slim_bindless_cutout_hdr/linear_linear",
        "luciora:terrain/slim_bindless_cutout_hdr/aniso"};
    return SelectBindlessForwardVariant<true, true, true>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainSlimBindlessTranslucentShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/slim_bindless_translucent/point",
        "luciora:terrain/slim_bindless_translucent/linear_point",
        "luciora:terrain/slim_bindless_translucent/linear_linear",
        "luciora:terrain/slim_bindless_translucent/aniso"};
    return SelectBindlessForwardVariant<true, true, false>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainSlimBindlessTranslucentHdrShaderDesc(uint32_t filterMode) noexcept {
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:terrain/slim_bindless_translucent_hdr/point",
        "luciora:terrain/slim_bindless_translucent_hdr/linear_point",
        "luciora:terrain/slim_bindless_translucent_hdr/linear_linear",
        "luciora:terrain/slim_bindless_translucent_hdr/aniso"};
    return SelectBindlessForwardVariant<true, true, true>(kIds, filterMode);
}

}  // namespace luciora::shaders
