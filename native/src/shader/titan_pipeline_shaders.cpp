#include "shader/titan_pipeline_shaders.h"

#include "builtin_shader_common.h"
#include "compiler/luisa_dsl_compile.h"

#include <array>

namespace luciora::shaders {
namespace {

luisa::compute::Attribute TitanSemantic(const char* name) {
    return luisa::compute::Attribute{name, ""};
}

struct TitanClusterVertexIn {
    luisa::int3 Origin;
    uint32_t ClusterIdPlusOne;
    luisa::uint4 Offsets;  // Hot, Cold, Dict, PageSlot
    uint32_t VertexId;
    [[nodiscard]] static auto luisa_compute_member_attributes() {
        return std::array{TitanSemantic("position"), TitanSemantic("normal"),
                          TitanSemantic("tangent"), TitanSemantic("vertex_id")};
    }
};

struct TitanClusterForwardVertexIn {
    luisa::int3 Origin;
    float Visibility;
    luisa::uint4 Offsets;  // Hot, Cold, Dict, PageSlot
    uint32_t VertexId;
    [[nodiscard]] static auto luisa_compute_member_attributes() {
        return std::array{TitanSemantic("position"), TitanSemantic("normal"),
                          TitanSemantic("tangent"), TitanSemantic("vertex_id")};
    }
};

struct TitanDepthVertexIn {
    luisa::int3 Origin;
    luisa::uint4 Offsets;  // Hot, Cold, Dict, PageSlot
    uint32_t VertexId;
    [[nodiscard]] static auto luisa_compute_member_attributes() {
        return std::array{TitanSemantic("position"), TitanSemantic("normal"),
                          TitanSemantic("vertex_id")};
    }
};

struct TitanVisSolidVarying {
    luisa::float4 Position;
    uint32_t PackedVis;
    LUISA_RASTER_VARYING_INTERPOLATION(FLAT)
};

struct TitanVisCutoutVarying {
    luisa::float4 Position;
    uint32_t PackedVis;
    luisa::float2 Uv;
    float Alpha;
    LUISA_RASTER_VARYING_INTERPOLATION(FLAT, CENTER_PERSPECTIVE, CENTER_PERSPECTIVE)
};

struct TitanCutoutDepthVarying {
    luisa::float4 Position;
    luisa::float2 Uv;
    float Alpha;
    LUISA_RASTER_VARYING_INTERPOLATION(CENTER_PERSPECTIVE, CENTER_PERSPECTIVE)
};

struct TitanRigidVertexIn {
    luisa::float3 LocalPos;
    luisa::float4 LocalNormal;
    luisa::float2 LocalUv;
    uint32_t InstanceId;
    [[nodiscard]] static auto luisa_compute_member_attributes() {
        return std::array{TitanSemantic("position"), TitanSemantic("normal"),
                          TitanSemantic("uv0"), TitanSemantic("instance_id")};
    }
};

struct TitanRigidVarying {
    luisa::float4 Position;
    luisa::float3 WorldRelPos;
    luisa::float3 PrevWorldRelPos;
    luisa::float3 WorldNormal;
    luisa::float2 Uv;
    luisa::float4 Color;
    luisa::float2 LightUv;
    uint32_t MaterialId;
    uint32_t PackedOverlay;
    LUISA_RASTER_VARYING_INTERPOLATION(
        CENTER_PERSPECTIVE, CENTER_PERSPECTIVE, CENTER_PERSPECTIVE,
        CENTER_PERSPECTIVE, CENTER_PERSPECTIVE, CENTER_PERSPECTIVE,
        FLAT, FLAT)
};

struct TitanGBufferOut {
    luisa::float4 GBufferA;
    luisa::uint4 GBufferB;
    luisa::uint4 GBufferC;
    luisa::float2 Velocity;
    float Reactive;
};

struct TitanTranslucentVertexIn {
    luisa::int3 Origin;
    float Visibility;
    luisa::uint3 Offsets;  // Face, Baked, PageSlot
    uint32_t VertexId;
    [[nodiscard]] static auto luisa_compute_member_attributes() {
        return std::array{TitanSemantic("position"), TitanSemantic("normal"),
                          TitanSemantic("tangent"), TitanSemantic("vertex_id")};
    }
};

}  // namespace
}  // namespace luciora::shaders

LUISA_STRUCT(luciora::shaders::TitanVisBufferParams,
             Projection, Rotation, Camera, ExtendedColor, Fraction, UseRgss,
             PixelSize, Cutoff, Pad){};
LUISA_STRUCT(luciora::shaders::TitanVisCutoutPixelParams, PixelSize, Cutoff, UseRgss){};
LUISA_STRUCT(luciora::shaders::TitanVisResolveParams,
             Projection, ViewRotation, UnjitteredProjection, PrevUnjitteredProjection,
             PrevViewRotation, CameraBlock, ScreenWidth, CameraFraction, ScreenHeight,
             PrevCameraDelta, HasTemporalHistory, AtlasPixelSize, MaterialCount, CompanionFlags){};
LUISA_STRUCT(luciora::shaders::TitanRigidVertexParams,
             Projection, ViewRotation, PrevCameraDelta, Pad){};
LUISA_STRUCT(luciora::shaders::TitanRigidPixelParams,
             ViewRotation, UnjitteredProjection, PrevUnjitteredProjection,
             PrevViewRotation, AlphaCutoff, HasTemporalHistory, MaterialCount, CompanionFlags){};
LUISA_STRUCT(luciora::shaders::TitanTileClassifyParams, Width, Height, Pad){};
LUISA_STRUCT(luciora::shaders::TitanMaterialWord, X, Y, Z, W){};
LUISA_STRUCT(luciora::shaders::TitanClusterVertexIn,
             Origin, ClusterIdPlusOne, Offsets, VertexId){};
LUISA_STRUCT(luciora::shaders::TitanClusterForwardVertexIn,
             Origin, Visibility, Offsets, VertexId){};
LUISA_STRUCT(luciora::shaders::TitanDepthVertexIn,
             Origin, Offsets, VertexId){};
LUISA_STRUCT(luciora::shaders::TitanVisSolidVarying, Position, PackedVis){};
LUISA_STRUCT(luciora::shaders::TitanVisCutoutVarying, Position, PackedVis, Uv, Alpha){};
LUISA_STRUCT(luciora::shaders::TitanCutoutDepthVarying, Position, Uv, Alpha){};
LUISA_STRUCT(luciora::shaders::TitanRigidVertexIn, LocalPos, LocalNormal, LocalUv, InstanceId){};
LUISA_STRUCT(luciora::shaders::TitanRigidVarying,
             Position, WorldRelPos, PrevWorldRelPos, WorldNormal, Uv, Color,
             LightUv, MaterialId, PackedOverlay){};
LUISA_STRUCT(luciora::shaders::TitanGBufferOut, GBufferA, GBufferB, GBufferC, Velocity, Reactive){};
LUISA_STRUCT(luciora::shaders::TitanTranslucentVertexIn, Origin, Visibility, Offsets, VertexId){};

namespace luciora::shaders {
namespace {

using namespace luisa::compute;  // NOLINT(google-build-using-namespace)

Float UnpackByteF(const UInt& value, uint32_t lane) {
    return cast<float>((value >> (8u * lane)) & 255u) * (1.f / 255.f);
}

Float4 UnpackRgba8(const UInt& word) {
    return make_float4(UnpackByteF(word, 0u), UnpackByteF(word, 1u), UnpackByteF(word, 2u), UnpackByteF(word, 3u));
}

Float3 UnpackTitanLocalPos(const UInt2& cornerWord) {
    return make_float3(
        cast<float>(cornerWord.x & 65535u) * (1.f / 2048.f) - 8.f,
        cast<float>(cornerWord.x >> 16u) * (1.f / 2048.f) - 8.f,
        cast<float>(cornerWord.y & 65535u) * (1.f / 2048.f) - 8.f);
}

Float2 OctEncode(const Float3& nRaw) {
    $float3 n = nRaw / luisa::compute::max(abs(nRaw.x) + abs(nRaw.y) + abs(nRaw.z), 1e-6f);
    $float2 e = n.xy();
    $if(n.z < 0.f) {
        $float ox = (1.f - abs(e.y)) * select(-1.f, 1.f, e.x >= 0.f);
        $float oy = (1.f - abs(e.x)) * select(-1.f, 1.f, e.y >= 0.f);
        e = make_float2(ox, oy);
    };
    return e;
}

UInt2 PackOct16(const Float3& n) {
    $float2 e = OctEncode(n) * 0.5f + 0.5f;
    $uint x = cast<uint32_t>(saturate(e.x) * 65535.f + 0.5f);
    $uint y = cast<uint32_t>(saturate(e.y) * 65535.f + 0.5f);
    return make_uint2(x, y);
}

UInt PackOct8(const Float3& n) {
    $float2 e = OctEncode(n) * 0.5f + 0.5f;
    $uint x = cast<uint32_t>(saturate(e.x) * 255.f + 0.5f);
    $uint y = cast<uint32_t>(saturate(e.y) * 255.f + 0.5f);
    return x | (y << 8u);
}

UInt FloatToHalfBits(const Float& value) {
    $float v = clamp(value, 0.f, 65504.f);
    $uint f = as<uint32_t>(v);
    $uint sign = (f >> 16u) & 0x8000u;
    $int exp = cast<int32_t>((f >> 23u) & 255u) - 127 + 15;
    $uint mant = f & 0x007FFFFFu;
    $uint normal = sign | (cast<uint32_t>(clamp(exp, 1, 30)) << 10u) | (mant >> 13u);
    $uint result = select(normal, sign, exp <= 0);
    return select(result, sign | 0x7BFFu, exp >= 31);
}

Float2 ComputeScreenVelocity(const Float3& relPos,
                             const Float3& prevRelPos,
                             const Float4x4& unjitteredProj,
                             const Float4x4& viewRot,
                             const Float4x4& prevUnjitteredProj,
                             const Float4x4& prevViewRot) {
    $float4 curClip = unjitteredProj * (viewRot * make_float4(relPos, 1.f));
    $float4 prevClip = prevUnjitteredProj * (prevViewRot * make_float4(prevRelPos, 1.f));
    $float2 curUv = (curClip.xy() / luisa::compute::max(abs(curClip.w), 1e-6f)) * 0.5f + 0.5f;
    $float2 prevUv = (prevClip.xy() / luisa::compute::max(abs(prevClip.w), 1e-6f)) * 0.5f + 0.5f;
    $bool valid = (curClip.w > 1e-5f) & (prevClip.w > 1e-5f);
    return select(make_float2(0.f), clamp(curUv - prevUv, make_float2(-1.f), make_float2(1.f)), valid);
}

Var<TerrainVarying> ShadeTitanForwardVertex(const Int3& origin,
                                            const Float& visibility,
                                            const UInt& hotOffset,
                                            const UInt& coldOffset,
                                            const UInt& dictOffset,
                                            const UInt& pageSlot,
                                            const UInt& vertexId,
                                            const Var<TerrainVertexParameters>& params,
                                            const BindlessVar& heap,
                                            const ImageVar<float>& lightmap,
                                            bool d3d) {
    auto loadMat4 = MakeLoadMat4Callable();
    $uint quadIdx = vertexId >> 2u;
    $uint corner = vertexId & 3u;
    $uint hotBase = hotOffset + quadIdx * 2u;
    $uint4 h0 = heap.buffer<uint4>(pageSlot).read(hotBase);
    $uint4 h1 = heap.buffer<uint4>(pageSlot).read(hotBase + 1u);
    $uint2 cornerWord = select(
        select(h1.zw(), h1.xy(), corner == 2u),
        select(h0.zw(), h0.xy(), corner == 0u),
        corner < 2u);
    $uint dictIdx = (h0.y >> 16u) | (h0.w & 0xFFFF0000u);
    $uint baseColorWord = (h1.y >> 16u) | (h1.w & 0xFFFF0000u);
    $uint4 cold = heap.buffer<uint4>(pageSlot).read(coldOffset + quadIdx);
    $uint dictBase = dictOffset + dictIdx * 3u;
    $uint4 uvWord = heap.buffer<uint4>(pageSlot).read(dictBase + (corner >> 1u));
    $uint2 uvBits = select(uvWord.zw(), uvWord.xy(), (corner & 1u) == 0u);
    $uint4 tintWord = heap.buffer<uint4>(pageSlot).read(dictBase + 2u);
    $uint packedTint = select(
        select(tintWord.w, tintWord.z, corner == 2u),
        select(tintWord.y, tintWord.x, corner == 0u),
        corner < 2u);

    $float3 localPos = UnpackTitanLocalPos(cornerWord);
    $float3 relPos = make_float3(
        localPos.x + cast<float>(origin.x - params.Camera[0]) - params.Fraction[0],
        localPos.y + cast<float>(origin.y - params.Camera[1]) - params.Fraction[1],
        localPos.z + cast<float>(origin.z - params.Camera[2]) - params.Fraction[2]);
    $float4 clip = loadMat4(params.Projection) * (loadMat4(params.Rotation) * make_float4(relPos, 1.f));
    if (d3d) clip.y = -clip.y;

    // Recover vanilla per-corner brightness = pure_voxel_ao (cold.y) * cardinal_shade (cold.x >> 24).
    $float cornerAo = select(
        select(UnpackByteF(cold.y, 3u), UnpackByteF(cold.y, 2u), corner == 2u),
        select(UnpackByteF(cold.y, 1u), UnpackByteF(cold.y, 0u), corner == 0u),
        corner < 2u);
    $float cardinalShade = UnpackByteF(cold.x, 3u);
    $float brightness = cornerAo * cardinalShade;

    $float4 baseCol = UnpackRgba8(baseColorWord);
    $float4 shadedBase = make_float4(baseCol.x * brightness, baseCol.y * brightness, baseCol.z * brightness, baseCol.w);

    $uint packedLight = select(cold.w, cold.z, corner < 2u) >> ((corner & 1u) * 16u);
    $float2 lightUv = make_float2(
        clamp(UnpackByteF(packedLight, 0u) + 0.03125f, 0.03125f, 0.96875f),
        clamp(UnpackByteF(packedLight, 1u) + 0.03125f, 0.03125f, 0.96875f));
    $float4 lm = lightmap.sample(lightUv, 0.f, SamplerFilter::LINEAR_POINT, SamplerAddress::EDGE);
    $float4 color = shadedBase * select(make_float4(1.f), UnpackRgba8(packedTint), params.ExtendedColor != 0u) * lm;
    $float xz = relPos.x * relPos.x + relPos.z * relPos.z;
    $float dist = sqrt(xz + relPos.y * relPos.y);

    Var<TerrainVarying> v;
    v.Position = clip;
    v.Color = color;
    v.Uv = make_float2(as<float>(uvBits.x), as<float>(uvBits.y));
    v.Fog = make_float2(dist, luisa::compute::max(sqrt(xz), abs(relPos.y)));
    v.Visibility = 1.f + (visibility - 1.f) * saturate((dist - 16.f) / 16.f);
    return v;
}

bool CompileWorldCanvas(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    auto vs = MakeScreenVertexKernel();
    RasterStageKernel<float4(float4, Image<float>)> ps =
        [](const Var<float4>& pos, ImageVar<float> scene) {
            auto decodeSrgb = MakeDecodeSrgbCallable();
            $float4 pixel = scene.read(make_uint2(cast<uint32_t>(pos.x), cast<uint32_t>(pos.y)));
            return make_float4(decodeSrgb(pixel.x), decodeSrgb(pixel.y), decodeSrgb(pixel.z), 1.f);
        };
    return compiler::CompileLuisaRasterKernel<WorldCanvasSignature>(target, vs, ps, out, error);
}

bool CompileTitanVisBufferSolid(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    RasterStageKernel<TitanVisSolidVarying(TitanClusterVertexIn, TitanVisBufferParams, BindlessArray)> vs =
        [d3d = target.D3D12](const Var<TitanClusterVertexIn>& in,
                             const Var<TitanVisBufferParams>& params,
                             BindlessVar heap) {
            auto loadMat4 = MakeLoadMat4Callable();
            $uint quadInCluster = in.VertexId >> 2u;
            $uint corner = in.VertexId & 3u;
            // Single-hop read directly from HotGeometryStream (no UV dictionary chase).
            $uint4 hotWord = heap.buffer<uint4>(in.Offsets.w).read(in.Offsets.x + quadInCluster * 2u + (corner >> 1u));
            $uint2 cornerWord = select(hotWord.zw(), hotWord.xy(), (corner & 1u) == 0u);
            $float3 localPos = UnpackTitanLocalPos(cornerWord);
            $float3 relPos = make_float3(
                localPos.x + cast<float>(in.Origin.x - params.Camera[0]) - params.Fraction[0],
                localPos.y + cast<float>(in.Origin.y - params.Camera[1]) - params.Fraction[1],
                localPos.z + cast<float>(in.Origin.z - params.Camera[2]) - params.Fraction[2]);
            $float4 clip = loadMat4(params.Projection) * (loadMat4(params.Rotation) * make_float4(relPos, 1.f));
            if (d3d) clip.y = -clip.y;
            Var<TitanVisSolidVarying> outV;
            outV.Position = clip;
            outV.PackedVis = (in.ClusterIdPlusOne << 6u) | (quadInCluster & 63u);
            return outV;
        };
    RasterStageKernel<uint32_t(TitanVisSolidVarying)> ps =
        [](const Var<TitanVisSolidVarying>& in) {
            return in.PackedVis;
        };
    return compiler::CompileLuisaRasterKernel<TitanVisBufferSolidSignature>(target, vs, ps, out, error);
}

bool CompileTitanVisBufferCutout(const compiler::LuisaTargetConfig& target, uint32_t filterMode, compiler::LuisaCompiledArtifact& out, std::string& error) {
    const SamplerFilter filter = ResolveAtlasFilter(filterMode, target.SamplerAnisotropy);
    RasterStageKernel<TitanVisCutoutVarying(TitanClusterVertexIn, TitanVisBufferParams, BindlessArray)> vs =
        [d3d = target.D3D12](const Var<TitanClusterVertexIn>& in,
                             const Var<TitanVisBufferParams>& params,
                             BindlessVar heap) {
            auto loadMat4 = MakeLoadMat4Callable();
            $uint quadInCluster = in.VertexId >> 2u;
            $uint corner = in.VertexId & 3u;
            $uint hotBase = in.Offsets.x + quadInCluster * 2u;
            $uint4 h0 = heap.buffer<uint4>(in.Offsets.w).read(hotBase);
            $uint4 h1 = heap.buffer<uint4>(in.Offsets.w).read(hotBase + 1u);
            $uint2 cornerWord = select(
                select(h1.zw(), h1.xy(), corner == 2u),
                select(h0.zw(), h0.xy(), corner == 0u),
                corner < 2u);
            $uint dictIdx = (h0.y >> 16u) | (h0.w & 0xFFFF0000u);
            $float baseA = UnpackByteF((h1.y >> 16u) | (h1.w & 0xFFFF0000u), 3u);
            $uint dictBase = in.Offsets.z + dictIdx * 3u;
            $uint4 uvWord = heap.buffer<uint4>(in.Offsets.w).read(dictBase + (corner >> 1u));
            $uint2 uvBits = select(uvWord.zw(), uvWord.xy(), (corner & 1u) == 0u);
            $uint4 tintWord = heap.buffer<uint4>(in.Offsets.w).read(dictBase + 2u);
            $uint packedTint = select(
                select(tintWord.w, tintWord.z, corner == 2u),
                select(tintWord.y, tintWord.x, corner == 0u),
                corner < 2u);
            $float tintA = UnpackByteF(packedTint, 3u);

            $float3 localPos = UnpackTitanLocalPos(cornerWord);
            $float3 relPos = make_float3(
                localPos.x + cast<float>(in.Origin.x - params.Camera[0]) - params.Fraction[0],
                localPos.y + cast<float>(in.Origin.y - params.Camera[1]) - params.Fraction[1],
                localPos.z + cast<float>(in.Origin.z - params.Camera[2]) - params.Fraction[2]);
            $float4 clip = loadMat4(params.Projection) * (loadMat4(params.Rotation) * make_float4(relPos, 1.f));
            if (d3d) clip.y = -clip.y;
            Var<TitanVisCutoutVarying> outV;
            outV.Position = clip;
            outV.PackedVis = (in.ClusterIdPlusOne << 6u) | (quadInCluster & 63u);
            outV.Uv = make_float2(as<float>(uvBits.x), as<float>(uvBits.y));
            outV.Alpha = select(1.f, baseA * tintA, params.ExtendedColor != 0u);
            return outV;
        };
    RasterStageKernel<uint32_t(TitanVisCutoutVarying, TitanVisCutoutPixelParams, Image<float>)> ps =
        [filter](const Var<TitanVisCutoutVarying>& in, const Var<TitanVisCutoutPixelParams>& params, ImageVar<float> atlas) {
            $float2 dx = ddx(in.Uv);
            $float2 dy = ddy(in.Uv);
            $float2 pixel = make_float2(params.PixelSize[0], params.PixelSize[1]);
            $float alpha = SampleTerrainAtlasRgss(atlas, in.Uv, dx, dy, pixel, params.UseRgss, filter).w * in.Alpha;
            $if(alpha < params.Cutoff) {
                raster_discard();
            };
            return in.PackedVis;
        };
    return compiler::CompileLuisaRasterKernel<TitanVisBufferCutoutSignature>(target, vs, ps, out, error);
}

bool CompileTitanVisBufferResolve(const compiler::LuisaTargetConfig& target, uint32_t filterMode, compiler::LuisaCompiledArtifact& out, std::string& error) {
    const SamplerFilter filter = ResolveAtlasFilter(filterMode, target.SamplerAnisotropy);
    Kernel2D kernel = [filter](const Var<TitanVisResolveParams>& params,
                               ImageVar<uint32_t> visBuffer,
                               BindlessVar heap,
                               BufferVar<TitanClusterInstanceData> clusters,
                               BufferVar<TitanMaterialWord> materials,
                               ImageVar<float> blockAtlas,
                               ImageVar<float> normalAtlas,
                               ImageVar<float> specularAtlas,
                               ImageVar<float> gbufferA,
                               ImageVar<uint32_t> gbufferB,
                               ImageVar<uint32_t> gbufferC,
                               ImageVar<float> velocityOut,
                               ImageVar<float> reactiveOut) {
        set_block_size(8u, 8u, 1u);
        auto decodeSrgb = MakeDecodeSrgbCallable();
        auto loadMat4 = MakeLoadMat4Callable();
        $uint2 px = dispatch_id().xy();
        $if((px.x < params.ScreenWidth) & (px.y < params.ScreenHeight)) {
            $uint vis = visBuffer.read(px).x;
            $if(vis != 0u) {
                $uint clusterIdx = (vis >> 6u) - 1u;
                $uint quadInCluster = vis & 63u;
                Var<TitanClusterInstanceData> cl = clusters.read(clusterIdx);
                $uint hotBase = cl.HotTexelOffset + quadInCluster * 2u;
                $uint4 h0 = heap.buffer<uint4>(cl.PageSlot).read(hotBase);
                $uint4 h1 = heap.buffer<uint4>(cl.PageSlot).read(hotBase + 1u);
                $uint4 cold = heap.buffer<uint4>(cl.PageSlot).read(cl.ColdTexelOffset + quadInCluster);
                $uint dictIdx = (h0.y >> 16u) | (h0.w & 0xFFFF0000u);
                $uint baseColorWord = (h1.y >> 16u) | (h1.w & 0xFFFF0000u);
                $uint dictBase = cl.DictTexelOffset + dictIdx * 3u;
                $uint4 d0 = heap.buffer<uint4>(cl.PageSlot).read(dictBase);
                $uint4 d1 = heap.buffer<uint4>(cl.PageSlot).read(dictBase + 1u);
                $uint4 d2 = heap.buffer<uint4>(cl.PageSlot).read(dictBase + 2u);

                $float3 baseOrigin = make_float3(
                    cast<float>(cl.Origin[0] - params.CameraBlock[0]) - params.CameraFraction[0],
                    cast<float>(cl.Origin[1] - params.CameraBlock[1]) - params.CameraFraction[1],
                    cast<float>(cl.Origin[2] - params.CameraBlock[2]) - params.CameraFraction[2]);
                $float3 r0 = baseOrigin + UnpackTitanLocalPos(h0.xy());
                $float3 r1 = baseOrigin + UnpackTitanLocalPos(h0.zw());
                $float3 r2 = baseOrigin + UnpackTitanLocalPos(h1.xy());
                $float3 r3 = baseOrigin + UnpackTitanLocalPos(h1.zw());

                $float4x4 proj = loadMat4(params.Projection);
                $float4x4 viewRot = loadMat4(params.ViewRotation);
                $float4 clip0 = proj * (viewRot * make_float4(r0, 1.f));
                $float4 clip1 = proj * (viewRot * make_float4(r1, 1.f));
                $float4 clip2 = proj * (viewRot * make_float4(r2, 1.f));
                $float4 clip3 = proj * (viewRot * make_float4(r3, 1.f));

                // Homogeneous clip-space barycentric reconstruction & partial derivatives (Burns & Hunt 2013).
                // Never divides by clip_i.w, remaining exact even when vertices lie behind the camera (clip.w <= 0).
                $float2 screenSz = make_float2(cast<float>(params.ScreenWidth), cast<float>(params.ScreenHeight));
                $float2 ndc = ((make_float2(px) + 0.5f) / screenSz) * 2.f - 1.f;
                $float3 pH = make_float3(ndc.x, ndc.y, 1.f);
                $float3 c0H = make_float3(clip0.x, clip0.y, clip0.w);
                $float3 c1H = make_float3(clip1.x, clip1.y, clip1.w);
                $float3 c2H = make_float3(clip2.x, clip2.y, clip2.w);
                $float3 c3H = make_float3(clip3.x, clip3.y, clip3.w);

                // Match quad_indices.cpp split diagonal: tri0=(0,1,2), tri1=(2,3,0) sharing diagonal 0->2.
                $float3 eDiag = cross(c0H, c2H);
                $float eSplit = dot(eDiag, pH);
                $float det1 = dot(eDiag, c3H);
                $bool useTri1 = (eSplit * det1) > 0.f;

                $float3 t0 = c0H;
                $float3 t1 = select(c1H, c3H, useTri1);
                $float3 t2 = c2H;
                $float3 rA = r0;
                $float3 rB = select(r1, r3, useTri1);
                $float3 rC = r2;

                $float2 uv0 = make_float2(as<float>(d0.x), as<float>(d0.y));
                $float2 uv1 = make_float2(as<float>(d0.z), as<float>(d0.w));
                $float2 uv2 = make_float2(as<float>(d1.x), as<float>(d1.y));
                $float2 uv3 = make_float2(as<float>(d1.z), as<float>(d1.w));
                $float2 triUv0 = uv0;
                $float2 triUv1 = select(uv1, uv3, useTri1);
                $float2 triUv2 = uv2;

                $float3 e0 = cross(t1, t2);
                $float3 e1 = cross(t2, t0);
                $float3 e2 = cross(t0, t1);
                $float u0 = dot(e0, pH);
                $float u1 = dot(e1, pH);
                $float u2 = dot(e2, pH);
                $float sumU = u0 + u1 + u2;
                $float safeSumU = select(sumU, select(-1e-8f, 1e-8f, sumU >= 0.f), abs(sumU) < 1e-8f);
                $float invSumU = 1.f / safeSumU;
                $float3 persp = make_float3(u0 * invSumU, u1 * invSumU, u2 * invSumU);

                $float dNdcX = 2.f / screenSz.x;
                $float dNdcY = 2.f / screenSz.y;
                $float3 dUdx = make_float3(e0.x, e1.x, e2.x) * dNdcX;
                $float3 dUdy = make_float3(e0.y, e1.y, e2.y) * dNdcY;
                $float dSdx = dUdx.x + dUdx.y + dUdx.z;
                $float dSdy = dUdy.x + dUdy.y + dUdy.z;
                $float2 dL0 = make_float2((dUdx.x - persp.x * dSdx) * invSumU, (dUdy.x - persp.x * dSdy) * invSumU);
                $float2 dL1 = make_float2((dUdx.y - persp.y * dSdx) * invSumU, (dUdy.y - persp.y * dSdy) * invSumU);
                $float2 dL2 = make_float2((dUdx.z - persp.z * dSdx) * invSumU, (dUdy.z - persp.z * dSdy) * invSumU);

                $float2 uv = triUv0 * persp.x + triUv1 * persp.y + triUv2 * persp.z;
                $float2 duvDx = triUv0 * dL0.x + triUv1 * dL1.x + triUv2 * dL2.x;
                $float2 duvDy = triUv0 * dL0.y + triUv1 * dL1.y + triUv2 * dL2.y;
                duvDx = clamp(duvDx, make_float2(-0.5f), make_float2(0.5f));
                duvDy = clamp(duvDy, make_float2(-0.5f), make_float2(0.5f));

                $float3 relPos = rA * persp.x + rB * persp.y + rC * persp.z;
                $float3 diagA = r2 - r0;
                $float3 diagB = r3 - r1;
                $float3 rawGeoN = cross(diagA, diagB);
                $float geoLenSq = dot(rawGeoN, rawGeoN);
                $float3 triGeoN = cross(rB - rA, rC - rA);
                $float3 geoN = normalize(select(triGeoN, rawGeoN, geoLenSq > 1e-10f) + make_float3(0.f, 1e-6f, 0.f));
                // Ensure geometric normal faces the camera for double-sided cross-plants/slabs.
                $float3 viewDir = normalize(-relPos);
                $float frontSign = select(-1.f, 1.f, dot(geoN, viewDir) >= 0.f);
                geoN *= frontSign;

                // Extract ColdShadingStream fields (cold.x[24..31] holds cardinalShade for 0B fallback).
                $uint matId = cold.x & 0xFFFFu;
                $uint pbrFlags = (cold.x >> 16u) & 0xFFu;
                $uint aoWord = cold.y;
                $float ao0 = UnpackByteF(aoWord, 0u);
                $float ao1 = UnpackByteF(aoWord, 1u);
                $float ao2 = UnpackByteF(aoWord, 2u);
                $float ao3 = UnpackByteF(aoWord, 3u);
                $float voxelAo = saturate(ao0 * persp.x + select(ao1, ao3, useTri1) * persp.y + ao2 * persp.z);

                auto unpackLight = [](const UInt& packed) {
                    return make_float2(cast<float>(packed & 255u) / 255.f, cast<float>((packed >> 8u) & 255u) / 255.f);
                };
                $float2 l0 = unpackLight(cold.z & 0xFFFFu);
                $float2 l1 = unpackLight(cold.z >> 16u);
                $float2 l2 = unpackLight(cold.w & 0xFFFFu);
                $float2 l3 = unpackLight(cold.w >> 16u);
                $float2 lightLm = saturate(l0 * persp.x + select(l1, l3, useTri1) * persp.y + l2 * persp.z);

                // Read GpuMaterialTable entry (4 x uint4 = 64B).
                $uint clampedMat = select(0u, matId, matId < params.MaterialCount);
                $uint matBase = clampedMat * 4u;
                Var<TitanMaterialWord> m0 = materials.read(matBase);
                Var<TitanMaterialWord> m1 = materials.read(matBase + 1u);
                Var<TitanMaterialWord> m2 = materials.read(matBase + 2u);
                Var<TitanMaterialWord> m3 = materials.read(matBase + 3u);
                $uint archetype = m0.Y;
                $float roughness = as<float>(m1.X);
                $float metallic = as<float>(m1.Y);
                $float reflectance = as<float>(m1.Z);
                $float emission = as<float>(m1.W);
                $float porosity = as<float>(m2.X);
                $float subsurface = as<float>(m2.Y);
                $float upwardWeight = as<float>(m2.Z);
                $float reactiveWeight = as<float>(m3.X);

                // Sample BlockAtlas (with optional RGSS) + pure stripped baseColor / optional FRAPI tint.
                $float2 atlasPixel = make_float2(params.AtlasPixelSize[0], params.AtlasPixelSize[1]);
                $uint useRgss = select(0u, 1u, (params.CompanionFlags & 4u) != 0u);
                $float4 texSample = SampleTerrainAtlasRgss(blockAtlas, uv, duvDx, duvDy, atlasPixel, useRgss, filter);
                $float4 baseColor = UnpackRgba8(baseColorWord);
                $float4 tint0 = UnpackRgba8(d2.x);
                $float4 tint1 = UnpackRgba8(d2.y);
                $float4 tint2 = UnpackRgba8(d2.z);
                $float4 tint3 = UnpackRgba8(d2.w);
                $float4 tint = tint0 * persp.x + select(tint1, tint3, useTri1) * persp.y + tint2 * persp.z;
                $bool extended = (params.CompanionFlags & 8u) != 0u;
                $float3 albedoSrgb = texSample.xyz() * baseColor.xyz() * select(make_float3(1.f), tint.xyz(), extended);
                $float3 albedoLinear = make_float3(decodeSrgb(albedoSrgb.x), decodeSrgb(albedoSrgb.y), decodeSrgb(albedoSrgb.z));

                // Construct analytical tangent frame (T, B, N) from active triangle edges + UV handedness.
                $float3 dp1 = rB - rA;
                $float3 dp2 = rC - rA;
                $float2 duv1 = triUv1 - triUv0;
                $float2 duv2 = triUv2 - triUv0;
                $float uvDet = duv1.x * duv2.y - duv1.y * duv2.x;
                $float safeUvDet = select(uvDet, select(-1e-6f, 1e-6f, uvDet >= 0.f), abs(uvDet) < 1e-6f);
                $float invUvDet = 1.f / safeUvDet;
                $float3 fallbackT = normalize(cross(geoN, select(make_float3(1.f, 0.f, 0.f), make_float3(0.f, 0.f, 1.f), abs(geoN.x) > 0.9f)));
                $float3 rawT = (dp1 * duv2.y - dp2 * duv1.y) * invUvDet;
                $float3 rawB = (dp2 * duv1.x - dp1 * duv2.x) * invUvDet;
                $bool validUvFrame = (abs(uvDet) > 1e-6f) & (dot(rawT, rawT) > 1e-10f);
                $float3 T = select(fallbackT, normalize(rawT), validUvFrame);
                T = normalize(T - geoN * dot(geoN, T));
                // OpenGL/LabPBR normal map +Y points along -V (up), matching -rawB.
                $float3 orthoB = normalize(cross(geoN, T));
                $float handedness = select(1.f, select(-1.f, 1.f, dot(orthoB, -rawB) >= 0.f), validUvFrame);
                $float3 B = orthoB * handedness;
                $float3 worldN = geoN;
                $float combinedAo = voxelAo;

                $if(((params.CompanionFlags & 1u) != 0u) & ((pbrFlags & 1u) != 0u)) {
                    $float4 nSample = normalAtlas.sample(uv, duvDx, duvDy, filter, SamplerAddress::EDGE);
                    // Match PbrMap.signed(): 128 -> exact 0.0.
                    $float2 tnXY = clamp((nSample.xy() * 255.f - 128.f) * (1.f / 127.f), make_float2(-1.f), make_float2(1.f));
                    $float tnZ = sqrt(luisa::compute::max(1.f - dot(tnXY, tnXY), 0.01f));
                    worldN = normalize(T * tnXY.x + B * tnXY.y + geoN * tnZ);
                    combinedAo = saturate(voxelAo * nSample.z);
                };
                // Blend cross-plant foliage normals upward so sunlit grass reads softly rather than harsh flat cards.
                worldN = normalize(lerp(worldN, make_float3(0.f, 1.f, 0.f), saturate(upwardWeight)));

                // PbrMap.transcode() already converted LabPBR/OldPBR into canonical GPU _s channels:
                // R = roughness, G = metallic, B = linear F0 reflectance, A = decoded emission.
                $float dielectricF0 = clamp(0.16f * reflectance * reflectance, 0.02f, 0.25f);
                $float sssOrPorosity = luisa::compute::max(subsurface, porosity);
                $if(((params.CompanionFlags & 2u) != 0u) & ((pbrFlags & 2u) != 0u)) {
                    $float4 sSample = specularAtlas.sample(uv, duvDx, duvDy, filter, SamplerAddress::EDGE);
                    roughness = saturate(sSample.x);
                    metallic = saturate(sSample.y);
                    dielectricF0 = clamp(sSample.z, 0.02f, 0.25f);
                    emission = luisa::compute::max(emission, sSample.w * 4.f);
                };
                roughness = clamp(roughness, 0.04f, 1.f);

                $uint surfFlags = kTitanSurfaceValid;
                $bool isMetal = metallic >= 0.5f;
                $bool isFoliage = (archetype == 4u) | (archetype == 5u);
                $bool hasSss = isFoliage | (subsurface > 0.02f);
                surfFlags = surfFlags | select(0u, kTitanSurfaceMetallic, isMetal);
                surfFlags = surfFlags | select(0u, kTitanSurfaceSubsurface, hasSss);
                surfFlags = surfFlags | select(0u, kTitanSurfaceFoliage, isFoliage);

                $uint rmByte = select(
                    cast<uint32_t>(saturate(dielectricF0 / 0.25f) * 255.f + 0.5f),
                    cast<uint32_t>(saturate(metallic) * 255.f + 0.5f),
                    isMetal);
                $uint roughByte = cast<uint32_t>(saturate(roughness) * 255.f + 0.5f);

                $uint2 nOct = PackOct16(worldN);
                $uint gnOct = PackOct8(geoN);
                $uint gC_y = (archetype & 0xFu) |
                             ((surfFlags & 0xFu) << 4u) |
                             (cast<uint32_t>(saturate(sssOrPorosity) * 255.f + 0.5f) << 8u);
                $uint gC_z = cast<uint32_t>(lightLm.x * 255.f + 0.5f) |
                             (cast<uint32_t>(lightLm.y * 255.f + 0.5f) << 8u);
                $uint gC_w = FloatToHalfBits(emission);

                $float2 vel = make_float2(0.f);
                $if(params.HasTemporalHistory != 0u) {
                    $float3 prevDelta = make_float3(params.PrevCameraDelta[0], params.PrevCameraDelta[1], params.PrevCameraDelta[2]);
                    vel = ComputeScreenVelocity(
                        relPos, relPos - prevDelta,
                        loadMat4(params.UnjitteredProjection), viewRot,
                        loadMat4(params.PrevUnjitteredProjection), loadMat4(params.PrevViewRotation));
                };

                gbufferA.write(px, make_float4(albedoLinear.x, albedoLinear.y, albedoLinear.z, combinedAo));
                gbufferB.write(px, make_uint4(nOct.x, nOct.y, gnOct, roughByte | (rmByte << 8u)));
                gbufferC.write(px, make_uint4(clampedMat, gC_y, gC_z, gC_w));
                velocityOut.write(px, make_float4(vel.x, vel.y, 0.f, 0.f));
                reactiveOut.write(px, make_float4(saturate(reactiveWeight), 0.f, 0.f, 1.f));
            };
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanVisResolveSignature>(target, kernel, out, error);
}

bool CompileTitanRigidGBuffer(const compiler::LuisaTargetConfig& target, bool cutout, bool linear, compiler::LuisaCompiledArtifact& out, std::string& error) {
    const SamplerFilter albedoFilter = linear ? SamplerFilter::LINEAR_POINT : SamplerFilter::POINT;
    RasterStageKernel<TitanRigidVarying(TitanRigidVertexIn, TitanRigidVertexParams, ByteBuffer)> vs =
        [d3d = target.D3D12](const Var<TitanRigidVertexIn>& in,
                             const Var<TitanRigidVertexParams>& params,
                             ByteBufferVar instances) {
            auto loadMat4 = MakeLoadMat4Callable();
            $uint base = in.InstanceId * 192u;
            $uint matId = instances.read<uint32_t>(base + 4u);
            $uint colorWord = instances.read<uint32_t>(base + 8u);
            $uint overlayWord = instances.read<uint32_t>(base + 12u);
            $uint lightWord = instances.read<uint32_t>(base + 16u);
            $uint hasPrev = instances.read<uint32_t>(base + 20u);

            $float4 c0 = instances.read<float4>(base + 24u);
            $float4 c1 = instances.read<float4>(base + 40u);
            $float4 c2 = instances.read<float4>(base + 56u);
            $float4 c3 = instances.read<float4>(base + 72u);
            $float4x4 worldRel = make_float4x4(c0, c1, c2, c3);

            $float4 p0 = instances.read<float4>(base + 88u);
            $float4 p1 = instances.read<float4>(base + 104u);
            $float4 p2 = instances.read<float4>(base + 120u);
            $float4 p3 = instances.read<float4>(base + 136u);
            $float4x4 prevWorldRel = make_float4x4(p0, p1, p2, p3);
            $float4 uvRect = instances.read<float4>(base + 176u);

            $float4 relPos = worldRel * make_float4(in.LocalPos, 1.f);
            // PoseHistory relocates prev_world_rel_matrix to the current camera origin, so both
            // tracked and untracked instances subtract PrevCameraDelta to enter previous camera space.
            $float3 prevDelta = make_float3(params.PrevCameraDelta[0], params.PrevCameraDelta[1], params.PrevCameraDelta[2]);
            $float4 prevPose = select(relPos, prevWorldRel * make_float4(in.LocalPos, 1.f), hasPrev != 0u);
            $float4 prevRel = prevPose - make_float4(prevDelta, 0.f);

            $float4 clip = loadMat4(params.Projection) * (loadMat4(params.ViewRotation) * relPos);
            if (d3d) clip.y = -clip.y;

            // Exact inverse-transpose (cofactor with determinant sign) matching InstanceShader.java.
            $float3 m0 = c0.xyz();
            $float3 m1 = c1.xyz();
            $float3 m2 = c2.xyz();
            $float3 cof0 = cross(m1, m2);
            $float3 cof1 = cross(m2, m0);
            $float3 cof2 = cross(m0, m1);
            $float det = dot(m0, cof0);
            $float detSign = select(1.f, -1.f, det < 0.f);
            $float3x3 normalMat = make_float3x3(cof0 * detSign, cof1 * detSign, cof2 * detSign);
            $float3 wN = normalize(normalMat * in.LocalNormal.xyz() + make_float3(0.f, 1e-6f, 0.f));

            $float2 mappedUv = make_float2(lerp(uvRect.x, uvRect.y, in.LocalUv.x),
                                           lerp(uvRect.z, uvRect.w, in.LocalUv.y));
            $float bl = cast<float>(lightWord & 0xFFFFu) / 240.f;
            $float sl = cast<float>((lightWord >> 16u) & 0xFFFFu) / 240.f;

            Var<TitanRigidVarying> v;
            v.Position = clip;
            v.WorldRelPos = relPos.xyz();
            v.PrevWorldRelPos = prevRel.xyz();
            v.WorldNormal = wN;
            v.Uv = mappedUv;
            v.Color = UnpackRgba8(colorWord).zyxw();
            v.LightUv = make_float2(saturate(bl), saturate(sl));
            v.MaterialId = matId;
            v.PackedOverlay = overlayWord;
            return v;
        };
    RasterStageKernel<TitanGBufferOut(TitanRigidVarying, TitanRigidPixelParams, Buffer<TitanMaterialWord>, Image<float>, Image<float>)> ps =
        [cutout, albedoFilter](const Var<TitanRigidVarying>& in,
                               const Var<TitanRigidPixelParams>& params,
                               BufferVar<TitanMaterialWord> materials,
                               ImageVar<float> albedoTex,
                               ImageVar<float> overlayTex) {
            auto decodeSrgb = MakeDecodeSrgbCallable();
            auto loadMat4 = MakeLoadMat4Callable();
            $float4 sampled = albedoTex.sample(in.Uv, albedoFilter, SamplerAddress::EDGE) * in.Color;
            if (cutout) {
                $float thresh = select(params.AlphaCutoff, 0.1f, params.AlphaCutoff <= 0.f);
                $if(sampled.w < thresh) {
                    raster_discard();
                };
            }
            $float3 albedoSrgb = sampled.xyz();
            $if((params.CompanionFlags & 1u) != 0u) {
                $uint2 ovSz = luisa::compute::max(overlayTex.size(), make_uint2(1u));
                $uint ovX = luisa::compute::min(in.PackedOverlay & 0xFFFFu, ovSz.x - 1u);
                $uint ovY = luisa::compute::min((in.PackedOverlay >> 16u) & 0xFFFFu, ovSz.y - 1u);
                $float4 ov = overlayTex.read(make_uint2(ovX, ovY));
                albedoSrgb = lerp(ov.xyz(), albedoSrgb, ov.w);
            };
            $float3 albedoLin = make_float3(decodeSrgb(albedoSrgb.x), decodeSrgb(albedoSrgb.y), decodeSrgb(albedoSrgb.z));
            $float3 n = normalize(in.WorldNormal + make_float3(0.f, 1e-6f, 0.f));
            $if((params.CompanionFlags & 8u) != 0u) {
                $float3 viewDir = normalize(-in.WorldRelPos);
                n *= select(-1.f, 1.f, dot(n, viewDir) >= 0.f);
            };

            $uint clampedMat = select(0u, in.MaterialId, in.MaterialId < params.MaterialCount);
            $uint matBase = clampedMat * 4u;
            Var<TitanMaterialWord> m0 = materials.read(matBase);
            Var<TitanMaterialWord> m1 = materials.read(matBase + 1u);
            Var<TitanMaterialWord> m2 = materials.read(matBase + 2u);
            Var<TitanMaterialWord> m3 = materials.read(matBase + 3u);
            $uint archetype = m0.Y;
            $float roughness = clamp(as<float>(m1.X), 0.04f, 1.f);
            $float metallic = as<float>(m1.Y);
            $float reflectance = as<float>(m1.Z);
            $float emission = as<float>(m1.W);
            $float sssOrPorosity = luisa::compute::max(as<float>(m2.X), as<float>(m2.Y));
            $float reactiveWeight = as<float>(m3.X);

            $bool isMetal = metallic >= 0.5f;
            $bool hasSss = (as<float>(m2.Y) > 0.02f);
            $uint surfFlags = kTitanSurfaceValid |
                              select(0u, kTitanSurfaceMetallic, isMetal) |
                              select(0u, kTitanSurfaceSubsurface, hasSss);
            $float dielectricF0 = clamp(0.16f * reflectance * reflectance, 0.02f, 0.25f);
            $uint rmByte = select(
                cast<uint32_t>(saturate(dielectricF0 / 0.25f) * 255.f + 0.5f),
                cast<uint32_t>(saturate(metallic) * 255.f + 0.5f),
                isMetal);
            $uint roughByte = cast<uint32_t>(saturate(roughness) * 255.f + 0.5f);
            $uint2 nOct = PackOct16(n);
            $uint gnOct = PackOct8(n);
            $uint gC_y = (archetype & 0xFu) |
                         ((surfFlags & 0xFu) << 4u) |
                         (cast<uint32_t>(saturate(sssOrPorosity) * 255.f + 0.5f) << 8u);
            $uint gC_z = cast<uint32_t>(in.LightUv.x * 255.f + 0.5f) |
                         (cast<uint32_t>(in.LightUv.y * 255.f + 0.5f) << 8u);
            $float2 vel = make_float2(0.f);
            $if(params.HasTemporalHistory != 0u) {
                vel = ComputeScreenVelocity(
                    in.WorldRelPos, in.PrevWorldRelPos,
                    loadMat4(params.UnjitteredProjection), loadMat4(params.ViewRotation),
                    loadMat4(params.PrevUnjitteredProjection), loadMat4(params.PrevViewRotation));
            };

            Var<TitanGBufferOut> outG;
            outG.GBufferA = make_float4(albedoLin.x, albedoLin.y, albedoLin.z, 1.f);
            outG.GBufferB = make_uint4(nOct.x, nOct.y, gnOct, roughByte | (rmByte << 8u));
            outG.GBufferC = make_uint4(clampedMat, gC_y, gC_z, FloatToHalfBits(emission));
            outG.Velocity = vel;
            outG.Reactive = saturate(luisa::compute::max(reactiveWeight, 0.25f));
            return outG;
        };
    return compiler::CompileLuisaRasterKernel<TitanRigidGBufferSignature>(target, vs, ps, out, error);
}

bool CompileTitanResolve0A(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel2D kernel = [](const Var<TitanTileClassifyParams>& params,
                         ImageVar<float> prelit0AColor,
                         ImageVar<float> preHdr0A,
                         ImageVar<float> gbufferA,
                         ImageVar<uint32_t> gbufferB,
                         ImageVar<uint32_t> gbufferC,
                         ImageVar<float> velocity) {
        set_block_size(8u, 8u, 1u);
        $uint2 px = dispatch_id().xy();
        $if((px.x < params.Width) & (px.y < params.Height)) {
            $float4 c = prelit0AColor.read(px);
            // Prelit0AColor is cleared to alpha = -1024.0; any touched 0A pixel owns the final surface.
            $if(c.w > -512.f) {
                preHdr0A.write(px, make_float4(c.x, c.y, c.z, 1.f));
                gbufferA.write(px, make_float4(0.f));
                gbufferB.write(px, make_uint4(0u));
                gbufferC.write(px, make_uint4(0u));
                velocity.write(px, make_float4(0.f));
            };
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanResolve0ASignature>(target, kernel, out, error);
}

bool CompileTitanTileClassify(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    const bool useWave = target.WaveOps && target.SubgroupArithmetic;
    Kernel2D kernel = [useWave](const Var<TitanTileClassifyParams>& params,
                                ImageVar<uint32_t> gbufferC,
                                ImageVar<float> mainDepth,
                                ImageVar<uint32_t> tileMask) {
        // Requires AddLuisaComputePassFullWorkgroups so all 64 lanes in partial edge tiles
        // run groupMask init, wave reduction, sync_block(), and tileMask writeback while only
        // in-bounds pixels read GBufferC and MainDepth.
        set_block_size(8u, 8u, 1u);
        Shared<uint32_t> groupMask{1u};
        $uint localIdx = thread_id().y * 8u + thread_id().x;
        $if(localIdx == 0u) {
            groupMask[0u] = 0u;
        };
        sync_block();

        $uint2 px = dispatch_id().xy();
        $uint bits = 0u;
        $if((px.x < params.Width) & (px.y < params.Height)) {
            $uint4 gc = gbufferC.read(px);
            $float d = mainDepth.read(px).x;
            $uint flags = (gc.y >> 4u) & 0xFu;
            $if((flags & kTitanSurfaceValid) == 0u) {
                bits = select(kTitanTilePrelit0A, kTitanTileSky, d <= 0.f);
            }
            $else {
                bits = kTitanTileStandardPbr;
                bits = bits | select(0u, kTitanTileMetallic, (flags & kTitanSurfaceMetallic) != 0u);
                bits = bits | select(0u, kTitanTileFoliageSss, (flags & (kTitanSurfaceSubsurface | kTitanSurfaceFoliage)) != 0u);
                bits = bits | select(0u, kTitanTileEmissive, gc.w != 0u);
            };
        };

        if (useWave) {
            $uint waveBits = warp_active_bit_or(bits);
            $if(warp_is_first_active_lane()) {
                $if(waveBits != 0u) {
                    groupMask.atomic(0u).fetch_or(waveBits);
                };
            };
        } else {
            $if(bits != 0u) {
                groupMask.atomic(0u).fetch_or(bits);
            };
        }
        sync_block();
        $if(localIdx == 0u) {
            $uint2 tileCoord = block_id().xy();
            $uint2 tileSz = make_uint2((params.Width + 7u) >> 3u, (params.Height + 7u) >> 3u);
            $if((tileCoord.x < tileSz.x) & (tileCoord.y < tileSz.y)) {
                tileMask.write(tileCoord, make_uint4(groupMask[0u], 0u, 0u, 0u));
            };
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanTileClassifySignature>(target, kernel, out, error);
}

bool CompileTitanTranslucent(const compiler::LuisaTargetConfig& target, uint32_t filterMode, bool hdr, compiler::LuisaCompiledArtifact& out, std::string& error) {
    const SamplerFilter filter = ResolveAtlasFilter(filterMode, target.SamplerAnisotropy);
    RasterStageKernel<TerrainVarying(TitanTranslucentVertexIn, TerrainVertexParameters, BindlessArray, Image<float>)> vs =
        [d3d = target.D3D12](const Var<TitanTranslucentVertexIn>& in,
                             const Var<TerrainVertexParameters>& params,
                             BindlessVar heap,
                             ImageVar<float> lightmap) {
            $uint coldOffset = in.Offsets.x + ((in.Offsets.y - in.Offsets.x) / 3u) * 2u;
            return ShadeTitanForwardVertex(
                in.Origin, in.Visibility, in.Offsets.x, coldOffset, in.Offsets.y, in.Offsets.z,
                in.VertexId, params, heap, lightmap, d3d);
        };
    if (!hdr) {
        RasterStageKernel<float4(TerrainVarying, TerrainPixelParameters, Image<float>,
                                 Image<float>, Image<float>, Image<float>, Image<float>)>
            ps = [filter](const Var<TerrainVarying>& in,
                          const Var<TerrainPixelParameters>& params,
                          ImageVar<float> atlas,
                          ImageVar<float> sky,
                          ImageVar<float> clouds,
                          ImageVar<float> cloudsDepth,
                          ImageVar<float> waterMask) {
                return ShadeTerrainPixel(in, params, atlas, sky, clouds, cloudsDepth, waterMask, true, false, filter);
            };
        return compiler::CompileLuisaRasterKernel<TitanTranslucentSignature>(target, vs, ps, out, error);
    }
    RasterStageKernel<TerrainHdrOut(TerrainVarying, TerrainPixelParameters, Image<float>,
                                    Image<float>, Image<float>, Image<float>, Image<float>)>
        ps = [filter](const Var<TerrainVarying>& in,
                      const Var<TerrainPixelParameters>& params,
                      ImageVar<float> atlas,
                      ImageVar<float> sky,
                      ImageVar<float> clouds,
                      ImageVar<float> cloudsDepth,
                      ImageVar<float> waterMask) {
            Var<TerrainHdrOut> outT;
            outT.Color = ShadeTerrainPixel(in, params, atlas, sky, clouds, cloudsDepth, waterMask, true, true, filter);
            outT.Reactive = saturate(outT.Color.w);
            return outT;
        };
    return compiler::CompileLuisaRasterKernel<TitanTranslucentSignature>(target, vs, ps, out, error);
}

bool CompileTitanClusterForward(const compiler::LuisaTargetConfig& target, bool cutout, bool hdr, uint32_t filterMode, compiler::LuisaCompiledArtifact& out, std::string& error) {
    const SamplerFilter filter = ResolveAtlasFilter(filterMode, target.SamplerAnisotropy);
    RasterStageKernel<TerrainVarying(TitanClusterForwardVertexIn, TerrainVertexParameters, BindlessArray, Image<float>)> vs =
        [d3d = target.D3D12](const Var<TitanClusterForwardVertexIn>& in,
                             const Var<TerrainVertexParameters>& params,
                             BindlessVar heap,
                             ImageVar<float> lightmap) {
            return ShadeTitanForwardVertex(
                in.Origin, in.Visibility, in.Offsets.x, in.Offsets.y, in.Offsets.z, in.Offsets.w,
                in.VertexId, params, heap, lightmap, d3d);
        };
    if (!hdr) {
        RasterStageKernel<float4(TerrainVarying, TerrainPixelParameters, Image<float>,
                                 Image<float>, Image<float>, Image<float>, Image<float>)>
            ps = [cutout, filter](const Var<TerrainVarying>& in,
                                  const Var<TerrainPixelParameters>& params,
                                  ImageVar<float> atlas,
                                  ImageVar<float> sky,
                                  ImageVar<float> clouds,
                                  ImageVar<float> cloudsDepth,
                                  ImageVar<float> waterMask) {
                return ShadeTerrainPixel(in, params, atlas, sky, clouds, cloudsDepth, waterMask, cutout, false, filter);
            };
        return compiler::CompileLuisaRasterKernel<TitanLdrForwardSignature>(target, vs, ps, out, error);
    }
    RasterStageKernel<TerrainHdrOut(TerrainVarying, TerrainPixelParameters, Image<float>,
                                    Image<float>, Image<float>, Image<float>, Image<float>)>
        ps = [cutout, filter](const Var<TerrainVarying>& in,
                              const Var<TerrainPixelParameters>& params,
                              ImageVar<float> atlas,
                              ImageVar<float> sky,
                              ImageVar<float> clouds,
                              ImageVar<float> cloudsDepth,
                              ImageVar<float> waterMask) {
            Var<TerrainHdrOut> outF;
            outF.Color = ShadeTerrainPixel(in, params, atlas, sky, clouds, cloudsDepth, waterMask, cutout, true, filter);
            outF.Reactive = cutout ? 1.f : 0.f;
            return outF;
        };
    return compiler::CompileLuisaRasterKernel<TitanHdrForwardSignature>(target, vs, ps, out, error);
}

bool CompileTitanDepth(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    RasterStageKernel<float4(TitanDepthVertexIn, TitanVisBufferParams, BindlessArray)> vs =
        [d3d = target.D3D12](const Var<TitanDepthVertexIn>& in,
                             const Var<TitanVisBufferParams>& params,
                             BindlessVar heap) {
            auto loadMat4 = MakeLoadMat4Callable();
            $uint quadInCluster = in.VertexId >> 2u;
            $uint corner = in.VertexId & 3u;
            $uint4 hotWord = heap.buffer<uint4>(in.Offsets.w).read(in.Offsets.x + quadInCluster * 2u + (corner >> 1u));
            $uint2 cornerWord = select(hotWord.zw(), hotWord.xy(), (corner & 1u) == 0u);
            $float3 localPos = UnpackTitanLocalPos(cornerWord);
            $float3 relPos = make_float3(
                localPos.x + cast<float>(in.Origin.x - params.Camera[0]) - params.Fraction[0],
                localPos.y + cast<float>(in.Origin.y - params.Camera[1]) - params.Fraction[1],
                localPos.z + cast<float>(in.Origin.z - params.Camera[2]) - params.Fraction[2]);
            $float4 clip = loadMat4(params.Projection) * (loadMat4(params.Rotation) * make_float4(relPos, 1.f));
            if (d3d) clip.y = -clip.y;
            return clip;
        };
    RasterStageKernel<void(float4)> ps = [](const Var<float4>&) {};
    return compiler::CompileLuisaRasterKernel<TitanDepthSignature>(target, vs, ps, out, error);
}

bool CompileTitanCutoutDepth(const compiler::LuisaTargetConfig& target, uint32_t filterMode, compiler::LuisaCompiledArtifact& out, std::string& error) {
    const SamplerFilter filter = ResolveAtlasFilter(filterMode, target.SamplerAnisotropy);
    RasterStageKernel<TitanCutoutDepthVarying(TitanDepthVertexIn, TitanVisBufferParams, BindlessArray)> vs =
        [d3d = target.D3D12](const Var<TitanDepthVertexIn>& in,
                             const Var<TitanVisBufferParams>& params,
                             BindlessVar heap) {
            auto loadMat4 = MakeLoadMat4Callable();
            $uint quadInCluster = in.VertexId >> 2u;
            $uint corner = in.VertexId & 3u;
            $uint hotBase = in.Offsets.x + quadInCluster * 2u;
            $uint4 h0 = heap.buffer<uint4>(in.Offsets.w).read(hotBase);
            $uint4 h1 = heap.buffer<uint4>(in.Offsets.w).read(hotBase + 1u);
            $uint2 cornerWord = select(
                select(h1.zw(), h1.xy(), corner == 2u),
                select(h0.zw(), h0.xy(), corner == 0u),
                corner < 2u);
            $uint dictIdx = (h0.y >> 16u) | (h0.w & 0xFFFF0000u);
            $float baseA = UnpackByteF((h1.y >> 16u) | (h1.w & 0xFFFF0000u), 3u);
            $uint dictBase = in.Offsets.z + dictIdx * 3u;
            $uint4 uvWord = heap.buffer<uint4>(in.Offsets.w).read(dictBase + (corner >> 1u));
            $uint2 uvBits = select(uvWord.zw(), uvWord.xy(), (corner & 1u) == 0u);
            $uint4 tintWord = heap.buffer<uint4>(in.Offsets.w).read(dictBase + 2u);
            $uint packedTint = select(
                select(tintWord.w, tintWord.z, corner == 2u),
                select(tintWord.y, tintWord.x, corner == 0u),
                corner < 2u);
            $float tintA = UnpackByteF(packedTint, 3u);

            $float3 localPos = UnpackTitanLocalPos(cornerWord);
            $float3 relPos = make_float3(
                localPos.x + cast<float>(in.Origin.x - params.Camera[0]) - params.Fraction[0],
                localPos.y + cast<float>(in.Origin.y - params.Camera[1]) - params.Fraction[1],
                localPos.z + cast<float>(in.Origin.z - params.Camera[2]) - params.Fraction[2]);
            $float4 clip = loadMat4(params.Projection) * (loadMat4(params.Rotation) * make_float4(relPos, 1.f));
            if (d3d) clip.y = -clip.y;
            Var<TitanCutoutDepthVarying> outV;
            outV.Position = clip;
            outV.Uv = make_float2(as<float>(uvBits.x), as<float>(uvBits.y));
            outV.Alpha = select(1.f, baseA * tintA, params.ExtendedColor != 0u);
            return outV;
        };
    RasterStageKernel<void(TitanCutoutDepthVarying, TitanVisCutoutPixelParams, Image<float>)> ps =
        [filter](const Var<TitanCutoutDepthVarying>& in, const Var<TitanVisCutoutPixelParams>& params, ImageVar<float> atlas) {
            $float2 dx = ddx(in.Uv);
            $float2 dy = ddy(in.Uv);
            $float2 pixel = make_float2(params.PixelSize[0], params.PixelSize[1]);
            $float alpha = SampleTerrainAtlasRgss(atlas, in.Uv, dx, dy, pixel, params.UseRgss, filter).w * in.Alpha;
            $if(alpha < params.Cutoff) {
                raster_discard();
            };
        };
    return compiler::CompileLuisaRasterKernel<TitanCutoutDepthSignature>(target, vs, ps, out, error);
}

template <uint32_t FilterMode>
bool CompileTitanCutoutDepthVariant(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    return CompileTitanCutoutDepth(target, FilterMode, out, error);
}

template <bool Cutout, bool Hdr, uint32_t FilterMode>
bool CompileTitanClusterForwardVariant(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    return CompileTitanClusterForward(target, Cutout, Hdr, FilterMode, out, error);
}

template <bool Cutout, bool Hdr>
compiler::LuisaRasterShaderDesc<TitanLdrForwardSignature> SelectClusterForwardVariant(
    const std::array<std::string_view, 4>& ids,
    uint32_t filterMode) noexcept {
    switch (filterMode) {
        case 0u: return {ids[0], &CompileTitanClusterForwardVariant<Cutout, Hdr, 0u>};
        case 1u: return {ids[1], &CompileTitanClusterForwardVariant<Cutout, Hdr, 1u>};
        case 2u: return {ids[2], &CompileTitanClusterForwardVariant<Cutout, Hdr, 2u>};
        default: return {ids[3], &CompileTitanClusterForwardVariant<Cutout, Hdr, 3u>};
    }
}

}  // namespace

compiler::LuisaRasterShaderDesc<WorldCanvasSignature> WorldCanvasShaderDesc() noexcept {
    return {"luciora:titan/world_canvas", &CompileWorldCanvas};
}

compiler::LuisaRasterShaderDesc<TitanVisBufferSolidSignature> TitanVisBufferSolidShaderDesc() noexcept {
    return {"luciora:titan/visbuffer_solid", &CompileTitanVisBufferSolid};
}

compiler::LuisaRasterShaderDesc<TitanVisBufferCutoutSignature> TitanVisBufferCutoutShaderDesc(uint32_t filterMode) noexcept {
    switch (filterMode) {
        case 0u: return {"luciora:titan/visbuffer_cutout_f0", [](const auto& t, auto& o, auto& e) { return CompileTitanVisBufferCutout(t, 0u, o, e); }};
        case 1u: return {"luciora:titan/visbuffer_cutout_f1", [](const auto& t, auto& o, auto& e) { return CompileTitanVisBufferCutout(t, 1u, o, e); }};
        case 2u: return {"luciora:titan/visbuffer_cutout_f2", [](const auto& t, auto& o, auto& e) { return CompileTitanVisBufferCutout(t, 2u, o, e); }};
        default: return {"luciora:titan/visbuffer_cutout_f3", [](const auto& t, auto& o, auto& e) { return CompileTitanVisBufferCutout(t, 3u, o, e); }};
    }
}

compiler::LuisaComputeShaderDesc<TitanVisResolveSignature> TitanVisBufferResolveShaderDesc(uint32_t filterMode) noexcept {
    switch (filterMode) {
        case 0u: return {"luciora:titan/visbuffer_resolve_f0", [](const auto& t, auto& o, auto& e) { return CompileTitanVisBufferResolve(t, 0u, o, e); }};
        case 1u: return {"luciora:titan/visbuffer_resolve_f1", [](const auto& t, auto& o, auto& e) { return CompileTitanVisBufferResolve(t, 1u, o, e); }};
        case 2u: return {"luciora:titan/visbuffer_resolve_f2", [](const auto& t, auto& o, auto& e) { return CompileTitanVisBufferResolve(t, 2u, o, e); }};
        default: return {"luciora:titan/visbuffer_resolve_f3", [](const auto& t, auto& o, auto& e) { return CompileTitanVisBufferResolve(t, 3u, o, e); }};
    }
}

compiler::LuisaRasterShaderDesc<TitanRigidGBufferSignature> TitanRigidGBufferShaderDesc(bool cutout, bool linear) noexcept {
    if (cutout) {
        if (linear) {
            return {"luciora:titan/rigid_gbuffer_cutout_lin", [](const auto& t, auto& o, auto& e) { return CompileTitanRigidGBuffer(t, true, true, o, e); }};
        }
        return {"luciora:titan/rigid_gbuffer_cutout", [](const auto& t, auto& o, auto& e) { return CompileTitanRigidGBuffer(t, true, false, o, e); }};
    }
    if (linear) {
        return {"luciora:titan/rigid_gbuffer_opaque_lin", [](const auto& t, auto& o, auto& e) { return CompileTitanRigidGBuffer(t, false, true, o, e); }};
    }
    return {"luciora:titan/rigid_gbuffer_opaque", [](const auto& t, auto& o, auto& e) { return CompileTitanRigidGBuffer(t, false, false, o, e); }};
}

compiler::LuisaComputeShaderDesc<TitanResolve0ASignature> TitanResolve0AShaderDesc() noexcept {
    return {"luciora:titan/resolve_0a", &CompileTitanResolve0A};
}

compiler::LuisaComputeShaderDesc<TitanTileClassifySignature> TitanTileClassifyShaderDesc() noexcept {
    return {"luciora:titan/tile_classify", &CompileTitanTileClassify};
}

compiler::LuisaRasterShaderDesc<TitanTranslucentSignature> TitanTranslucentShaderDesc(uint32_t filterMode) noexcept {
    switch (filterMode) {
        case 0u: return {"luciora:titan/translucent_f0", [](const auto& t, auto& o, auto& e) { return CompileTitanTranslucent(t, 0u, true, o, e); }};
        case 1u: return {"luciora:titan/translucent_f1", [](const auto& t, auto& o, auto& e) { return CompileTitanTranslucent(t, 1u, true, o, e); }};
        case 2u: return {"luciora:titan/translucent_f2", [](const auto& t, auto& o, auto& e) { return CompileTitanTranslucent(t, 2u, true, o, e); }};
        default: return {"luciora:titan/translucent_f3", [](const auto& t, auto& o, auto& e) { return CompileTitanTranslucent(t, 3u, true, o, e); }};
    }
}

compiler::LuisaRasterShaderDesc<TitanTranslucentSignature> TitanTranslucentLdrShaderDesc(uint32_t filterMode) noexcept {
    switch (filterMode) {
        case 0u: return {"luciora:titan/translucent_ldr_f0", [](const auto& t, auto& o, auto& e) { return CompileTitanTranslucent(t, 0u, false, o, e); }};
        case 1u: return {"luciora:titan/translucent_ldr_f1", [](const auto& t, auto& o, auto& e) { return CompileTitanTranslucent(t, 1u, false, o, e); }};
        case 2u: return {"luciora:titan/translucent_ldr_f2", [](const auto& t, auto& o, auto& e) { return CompileTitanTranslucent(t, 2u, false, o, e); }};
        default: return {"luciora:titan/translucent_ldr_f3", [](const auto& t, auto& o, auto& e) { return CompileTitanTranslucent(t, 3u, false, o, e); }};
    }
}

compiler::LuisaRasterShaderDesc<TitanLdrForwardSignature> TitanLdrForwardShaderDesc(bool cutout, uint32_t filterMode) noexcept {
    if (cutout) {
        static constexpr std::array<std::string_view, 4> kIds{
            "luciora:titan/ldr_cutout_f0", "luciora:titan/ldr_cutout_f1",
            "luciora:titan/ldr_cutout_f2", "luciora:titan/ldr_cutout_f3"};
        return SelectClusterForwardVariant<true, false>(kIds, filterMode);
    }
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:titan/ldr_solid_f0", "luciora:titan/ldr_solid_f1",
        "luciora:titan/ldr_solid_f2", "luciora:titan/ldr_solid_f3"};
    return SelectClusterForwardVariant<false, false>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TitanHdrForwardSignature> TitanHdrForwardShaderDesc(bool cutout, uint32_t filterMode) noexcept {
    if (cutout) {
        static constexpr std::array<std::string_view, 4> kIds{
            "luciora:titan/hdr_cutout_f0", "luciora:titan/hdr_cutout_f1",
            "luciora:titan/hdr_cutout_f2", "luciora:titan/hdr_cutout_f3"};
        return SelectClusterForwardVariant<true, true>(kIds, filterMode);
    }
    static constexpr std::array<std::string_view, 4> kIds{
        "luciora:titan/hdr_solid_f0", "luciora:titan/hdr_solid_f1",
        "luciora:titan/hdr_solid_f2", "luciora:titan/hdr_solid_f3"};
    return SelectClusterForwardVariant<false, true>(kIds, filterMode);
}

compiler::LuisaRasterShaderDesc<TitanDepthSignature> TitanDepthShaderDesc() noexcept {
    return {"luciora:titan/depth", &CompileTitanDepth};
}

compiler::LuisaRasterShaderDesc<TitanCutoutDepthSignature> TitanCutoutDepthShaderDesc(uint32_t filterMode) noexcept {
    switch (filterMode) {
        case 0u: return {"luciora:titan/cutout_depth/point", &CompileTitanCutoutDepthVariant<0u>};
        case 1u: return {"luciora:titan/cutout_depth/linear_point", &CompileTitanCutoutDepthVariant<1u>};
        case 2u: return {"luciora:titan/cutout_depth/linear_linear", &CompileTitanCutoutDepthVariant<2u>};
        default: return {"luciora:titan/cutout_depth/aniso", &CompileTitanCutoutDepthVariant<3u>};
    }
}

}  // namespace luciora::shaders
