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

struct TitanLdrVertexIn {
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
    luisa::float2 OverlayUv;
    uint32_t MaterialId;
    LUISA_RASTER_VARYING_INTERPOLATION(
        CENTER_PERSPECTIVE, CENTER_PERSPECTIVE, CENTER_PERSPECTIVE,
        CENTER_PERSPECTIVE, CENTER_PERSPECTIVE, CENTER_PERSPECTIVE,
        CENTER_PERSPECTIVE, FLAT)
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

struct TitanTranslucentVarying {
    luisa::float4 Position;
    luisa::float4 Color;
    luisa::float2 Uv;
    luisa::float2 Fog;
    float Visibility;
    LUISA_RASTER_VARYING_INTERPOLATION(
        CENTER_PERSPECTIVE, CENTER_PERSPECTIVE, CENTER_PERSPECTIVE, CENTER_PERSPECTIVE)
};

struct TitanHdrTargetOut {
    luisa::float4 Color;
    float Reactive;
};

}  // namespace
}  // namespace luciora::shaders

LUISA_STRUCT(luciora::shaders::TitanClusterInstanceData,
             Origin, ClusterIdPlusOne, HotTexelOffset, ColdTexelOffset,
             DictTexelOffset, PageSlot, Visibility, Flags, Pad){};
LUISA_STRUCT(luciora::shaders::TitanVisBufferParams,
             Projection, Rotation, Camera, ExtendedColor, Fraction, UseRgss,
             PixelSize, Cutoff, Pad){};
LUISA_STRUCT(luciora::shaders::TitanVisResolveParams,
             Projection, ViewRotation, UnjitteredProjection, PrevUnjitteredProjection,
             PrevViewRotation, CameraBlock, ScreenWidth, CameraFraction, ScreenHeight,
             PrevCameraDelta, HasTemporalHistory, AtlasPixelSize, MaterialCount, CompanionFlags){};
LUISA_STRUCT(luciora::shaders::TitanRigidVertexParams,
             Projection, ViewRotation, PrevCameraDelta, Pad){};
LUISA_STRUCT(luciora::shaders::TitanRigidPixelParams,
             ViewRotation, UnjitteredProjection, PrevUnjitteredProjection,
             PrevViewRotation, AlphaCutoff, HasTemporalHistory, MaterialCount, CompanionFlags){};
LUISA_STRUCT(luciora::shaders::TitanTranslucentVertexParams,
             Projection, Rotation, Camera, ExtendedColor, Fraction, Pad){};
LUISA_STRUCT(luciora::shaders::TitanTranslucentPixelParams,
             FogColor, FogDistances, PixelSize, Cutoff, UseRgss){};
LUISA_STRUCT(luciora::shaders::TitanTileClassifyParams, Width, Height, Pad){};
LUISA_STRUCT(luciora::shaders::TitanMaterialWord, X, Y, Z, W){};
LUISA_STRUCT(luciora::shaders::TitanClusterVertexIn,
             Origin, ClusterIdPlusOne, Offsets, VertexId){};
LUISA_STRUCT(luciora::shaders::TitanLdrVertexIn,
             Origin, Offsets, VertexId){};
LUISA_STRUCT(luciora::shaders::TitanVisSolidVarying, Position, PackedVis){};
LUISA_STRUCT(luciora::shaders::TitanVisCutoutVarying, Position, PackedVis, Uv, Alpha){};
LUISA_STRUCT(luciora::shaders::TitanRigidVertexIn, LocalPos, LocalNormal, LocalUv, InstanceId){};
LUISA_STRUCT(luciora::shaders::TitanRigidVarying,
             Position, WorldRelPos, PrevWorldRelPos, WorldNormal, Uv, Color,
             LightUv, OverlayUv, MaterialId){};
LUISA_STRUCT(luciora::shaders::TitanGBufferOut, GBufferA, GBufferB, GBufferC, Velocity, Reactive){};
LUISA_STRUCT(luciora::shaders::TitanTranslucentVertexIn, Origin, Visibility, Offsets, VertexId){};
LUISA_STRUCT(luciora::shaders::TitanTranslucentVarying, Position, Color, Uv, Fog, Visibility){};
LUISA_STRUCT(luciora::shaders::TitanHdrTargetOut, Color, Reactive){};

namespace luciora::shaders {
namespace {

using namespace luisa::compute;  // NOLINT(google-build-using-namespace)

SamplerFilter ResolveTitanFilter(uint32_t filterMode, bool supportsAniso) noexcept {
    switch (filterMode) {
        case 0u: return SamplerFilter::POINT;
        case 1u: return SamplerFilter::LINEAR_POINT;
        case 2u: return SamplerFilter::LINEAR_LINEAR;
        default: return supportsAniso ? SamplerFilter::ANISOTROPIC : SamplerFilter::LINEAR_LINEAR;
    }
}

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
    const SamplerFilter filter = ResolveTitanFilter(filterMode, target.SamplerAnisotropy);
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
    RasterStageKernel<uint32_t(TitanVisCutoutVarying, Image<float>)> ps =
        [filter](const Var<TitanVisCutoutVarying>& in, ImageVar<float> atlas) {
            $float2 dx = ddx(in.Uv);
            $float2 dy = ddy(in.Uv);
            $float alpha = atlas.sample(in.Uv, dx, dy, filter, SamplerAddress::EDGE).w * in.Alpha;
            $if(alpha < 0.5f) {
                raster_discard();
            };
            return in.PackedVis;
        };
    return compiler::CompileLuisaRasterKernel<TitanVisBufferCutoutSignature>(target, vs, ps, out, error);
}

bool CompileTitanVisBufferResolve(const compiler::LuisaTargetConfig& target, uint32_t filterMode, compiler::LuisaCompiledArtifact& out, std::string& error) {
    const SamplerFilter filter = ResolveTitanFilter(filterMode, target.SamplerAnisotropy);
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

                $float2 screenSz = make_float2(cast<float>(params.ScreenWidth), cast<float>(params.ScreenHeight));
                $float w0 = 1.f / luisa::compute::max(abs(clip0.w), 1e-6f);
                $float w1 = 1.f / luisa::compute::max(abs(clip1.w), 1e-6f);
                $float w2 = 1.f / luisa::compute::max(abs(clip2.w), 1e-6f);
                $float w3 = 1.f / luisa::compute::max(abs(clip3.w), 1e-6f);
                // Clip space y is Vulkan Y-down (-1 top, +1 bottom) on both backends before D3D12 VS flip.
                $float2 s0 = (clip0.xy() * w0 * 0.5f + 0.5f) * screenSz;
                $float2 s1 = (clip1.xy() * w1 * 0.5f + 0.5f) * screenSz;
                $float2 s2 = (clip2.xy() * w2 * 0.5f + 0.5f) * screenSz;
                $float2 s3 = (clip3.xy() * w3 * 0.5f + 0.5f) * screenSz;
                $float2 pCenter = make_float2(px) + 0.5f;

                // Match quad_indices.cpp split diagonal: tri0=(0,1,2), tri1=(2,3,0).
                auto edge2d = [](const Float2& a, const Float2& b, const Float2& p) {
                    return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
                };
                $float eSplit = edge2d(s0, s2, pCenter);
                $float area1 = edge2d(s2, s3, s0);
                // Select triangle whose signed split matches tri1=(2,3,0)'s orientation sign (winding-invariant).
                $bool useTri1 = (eSplit * area1) > 0.f;
                $float2 triP0 = s0;
                $float2 triP1 = select(s1, s3, useTri1);
                $float2 triP2 = s2;
                $float3 triW = select(make_float3(w0, w1, w2), make_float3(w0, w3, w2), useTri1);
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

                // Analytical screen-space barycentrics & partial derivatives (perspective-correct).
                $float2 e1 = triP1 - triP0;
                $float2 e2 = triP2 - triP0;
                $float det = e1.x * e2.y - e1.y * e2.x;
                $float invDet = 1.f / select(det, select(-1e-6f, 1e-6f, det >= 0.f), abs(det) < 1e-6f);
                $float2 dP = pCenter - triP0;
                $float2 dB1 = make_float2(e2.y * invDet, -e2.x * invDet);
                $float2 dB2 = make_float2(-e1.y * invDet, e1.x * invDet);
                $float b1 = dB1.x * dP.x + dB1.y * dP.y;
                $float b2 = dB2.x * dP.x + dB2.y * dP.y;
                $float b0 = 1.f - b1 - b2;
                $float2 dB0 = -(dB1 + dB2);

                // Clamp wildly extrapolated edge pixels slightly for robustness against sub-pixel slivers.
                $float pw0 = b0 * triW.x;
                $float pw1 = b1 * triW.y;
                $float pw2 = b2 * triW.z;
                $float invSumW = 1.f / luisa::compute::max(pw0 + pw1 + pw2, 1e-8f);
                $float3 persp = make_float3(pw0 * invSumW, pw1 * invSumW, pw2 * invSumW);

                $float2 dpw0 = dB0 * triW.x;
                $float2 dpw1 = dB1 * triW.y;
                $float2 dpw2 = dB2 * triW.z;
                $float2 dSumW = dpw0 + dpw1 + dpw2;
                $float2 dL0 = (dpw0 - dSumW * persp.x) * invSumW;
                $float2 dL1 = (dpw1 - dSumW * persp.y) * invSumW;
                $float2 dL2 = (dpw2 - dSumW * persp.z) * invSumW;

                $float2 uv = triUv0 * persp.x + triUv1 * persp.y + triUv2 * persp.z;
                $float2 duvDx = triUv0 * dL0.x + triUv1 * dL1.x + triUv2 * dL2.x;
                $float2 duvDy = triUv0 * dL0.y + triUv1 * dL1.y + triUv2 * dL2.y;
                // Clamp gradients to prevent driver timeouts/blurring on grazing slivers.
                duvDx = clamp(duvDx, make_float2(-0.5f), make_float2(0.5f));
                duvDy = clamp(duvDy, make_float2(-0.5f), make_float2(0.5f));

                $float3 relPos = rA * persp.x + rB * persp.y + rC * persp.z;
                $float3 diagA = r2 - r0;
                $float3 diagB = r3 - r1;
                $float3 rawGeoN = cross(diagA, diagB);
                $float geoLenSq = dot(rawGeoN, rawGeoN);
                $float3 triGeoN = cross(r1 - r0, r2 - r0);
                $float3 geoN = normalize(select(triGeoN, rawGeoN, geoLenSq > 1e-10f) + make_float3(0.f, 1e-6f, 0.f));
                // Ensure geometric normal faces the camera for double-sided cross-plants/slabs.
                $float3 viewDir = normalize(-relPos);
                $float frontSign = select(-1.f, 1.f, dot(geoN, viewDir) >= 0.f);
                geoN *= frontSign;

                // Extract ColdShadingStream fields.
                $uint matId = cold.x & 0xFFFFu;
                $uint pbrFlags = cold.x >> 16u;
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

                // Sample BlockAtlas + optional pure tint.
                $float4 texSample = blockAtlas.sample(uv, duvDx, duvDy, filter, SamplerAddress::EDGE);
                $float4 baseColor = UnpackRgba8(baseColorWord);
                $float4 tint0 = UnpackRgba8(d2.x);
                $float4 tint1 = UnpackRgba8(d2.y);
                $float4 tint2 = UnpackRgba8(d2.z);
                $float4 tint3 = UnpackRgba8(d2.w);
                $float4 tint = tint0 * persp.x + select(tint1, tint3, useTri1) * persp.y + tint2 * persp.z;
                $bool extended = (params.CompanionFlags & 8u) != 0u;
                $float3 albedoSrgb = texSample.xyz() * baseColor.xyz() * select(make_float3(1.f), tint.xyz(), extended);
                $float3 albedoLinear = make_float3(decodeSrgb(albedoSrgb.x), decodeSrgb(albedoSrgb.y), decodeSrgb(albedoSrgb.z));

                // Construct analytical tangent frame (T, B, N) from quad edges + UVs.
                $float3 dp1 = r1 - r0;
                $float3 dp2 = r2 - r0;
                $float2 duv1 = uv1 - uv0;
                $float2 duv2 = uv2 - uv0;
                $float uvDet = duv1.x * duv2.y - duv1.y * duv2.x;
                $float3 T = select(
                    normalize(cross(geoN, select(make_float3(1.f, 0.f, 0.f), make_float3(0.f, 0.f, 1.f), abs(geoN.x) > 0.9f))),
                    normalize((dp1 * duv2.y - dp2 * duv1.y) / select(uvDet, 1e-6f, abs(uvDet) < 1e-6f)),
                    abs(uvDet) > 1e-6f);
                T = normalize(T - geoN * dot(geoN, T));
                $float3 B = normalize(cross(geoN, T));
                $float3 worldN = geoN;
                $float combinedAo = voxelAo;

                $if(((params.CompanionFlags & 1u) != 0u) & ((pbrFlags & 1u) != 0u)) {
                    $float4 nSample = normalAtlas.sample(uv, duvDx, duvDy, filter, SamplerAddress::EDGE);
                    $float2 tnXY = nSample.xy() * 2.f - 1.f;
                    $float tnZ = sqrt(luisa::compute::max(1.f - dot(tnXY, tnXY), 0.01f));
                    worldN = normalize(T * tnXY.x + B * tnXY.y + geoN * tnZ);
                    combinedAo = saturate(voxelAo * nSample.z);
                };
                // Blend cross-plant foliage normals upward so sunlit grass reads softly rather than harsh flat cards.
                worldN = normalize(lerp(worldN, make_float3(0.f, 1.f, 0.f), saturate(upwardWeight)));

                $float sssOrPorosity = luisa::compute::max(subsurface, porosity);
                $if(((params.CompanionFlags & 2u) != 0u) & ((pbrFlags & 2u) != 0u)) {
                    $float4 sSample = specularAtlas.sample(uv, duvDx, duvDy, filter, SamplerAddress::EDGE);
                    $float smoothness = sSample.x;
                    roughness = saturate(1.f - smoothness);
                    $float metalByte = sSample.y;
                    $if(metalByte >= (229.5f / 255.f)) {
                        metallic = 1.f;
                        reflectance = 1.f;
                    }
                    $else {
                        metallic = 0.f;
                        reflectance = saturate(metalByte * (255.f / 229.f));
                    };
                    $float sssByte = sSample.z;
                    $if(sssByte > (64.f / 255.f)) {
                        subsurface = saturate((sssByte - 64.f / 255.f) / (191.f / 255.f));
                    };
                    $float emByte = sSample.w;
                    emission = luisa::compute::max(emission, select(emByte, 0.f, emByte >= (254.5f / 255.f)) * 4.f);
                    sssOrPorosity = luisa::compute::max(subsurface, porosity);
                };
                roughness = clamp(roughness, 0.04f, 1.f);

                $uint surfFlags = kTitanSurfaceValid;
                $bool isMetal = metallic >= 0.5f;
                $bool isFoliage = (archetype == 4u) | (archetype == 5u);
                $bool hasSss = isFoliage | (subsurface > 0.02f);
                surfFlags = surfFlags | select(0u, kTitanSurfaceMetallic, isMetal);
                surfFlags = surfFlags | select(0u, kTitanSurfaceSubsurface, hasSss);
                surfFlags = surfFlags | select(0u, kTitanSurfaceFoliage, isFoliage);

                $float dielectricF0 = clamp(0.16f * reflectance * reflectance, 0.02f, 0.25f);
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

bool CompileTitanRigidGBuffer(const compiler::LuisaTargetConfig& target, bool cutout, compiler::LuisaCompiledArtifact& out, std::string& error) {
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
            $float3 prevDelta = make_float3(params.PrevCameraDelta[0], params.PrevCameraDelta[1], params.PrevCameraDelta[2]);
            $float4 prevRel = select(
                relPos - make_float4(prevDelta, 0.f),
                prevWorldRel * make_float4(in.LocalPos, 1.f),
                hasPrev != 0u);

            $float4 clip = loadMat4(params.Projection) * (loadMat4(params.ViewRotation) * relPos);
            if (d3d) clip.y = -clip.y;

            $float3x3 rotMat = make_float3x3(c0.xyz(), c1.xyz(), c2.xyz());
            $float3 wN = normalize(rotMat * in.LocalNormal.xyz() + make_float3(0.f, 1e-6f, 0.f));

            $float2 mappedUv = make_float2(lerp(uvRect.x, uvRect.y, in.LocalUv.x),
                                           lerp(uvRect.z, uvRect.w, in.LocalUv.y));
            $float bl = cast<float>(lightWord & 0xFFFFu) / 240.f;
            $float sl = cast<float>((lightWord >> 16u) & 0xFFFFu) / 240.f;
            $float ovU = cast<float>(overlayWord & 0xFFFFu) / 16.f;
            $float ovV = cast<float>((overlayWord >> 16u) & 0xFFFFu) / 16.f;

            Var<TitanRigidVarying> v;
            v.Position = clip;
            v.WorldRelPos = relPos.xyz();
            v.PrevWorldRelPos = prevRel.xyz();
            v.WorldNormal = wN;
            v.Uv = mappedUv;
            v.Color = UnpackRgba8(colorWord).zyxw();
            v.LightUv = make_float2(saturate(bl), saturate(sl));
            v.OverlayUv = make_float2(ovU, ovV);
            v.MaterialId = matId;
            return v;
        };
    RasterStageKernel<TitanGBufferOut(TitanRigidVarying, TitanRigidPixelParams, Buffer<TitanMaterialWord>, Image<float>, Image<float>)> ps =
        [cutout](const Var<TitanRigidVarying>& in,
                 const Var<TitanRigidPixelParams>& params,
                 BufferVar<TitanMaterialWord> materials,
                 ImageVar<float> albedoTex,
                 ImageVar<float> overlayTex) {
            auto decodeSrgb = MakeDecodeSrgbCallable();
            auto loadMat4 = MakeLoadMat4Callable();
            $float4 sampled = albedoTex.sample(in.Uv, SamplerFilter::POINT, SamplerAddress::EDGE) * in.Color;
            if (cutout) {
                $float thresh = select(params.AlphaCutoff, 0.1f, params.AlphaCutoff <= 0.f);
                $if(sampled.w < thresh) {
                    raster_discard();
                };
            }
            $float3 albedoSrgb = sampled.xyz();
            $if((params.CompanionFlags & 1u) != 0u) {
                $float4 ov = overlayTex.sample(saturate(in.OverlayUv), SamplerFilter::POINT, SamplerAddress::EDGE);
                albedoSrgb = lerp(ov.xyz(), albedoSrgb, ov.w);
            };
            $float3 albedoLin = make_float3(decodeSrgb(albedoSrgb.x), decodeSrgb(albedoSrgb.y), decodeSrgb(albedoSrgb.z));
            $float3 n = normalize(in.WorldNormal + make_float3(0.f, 1e-6f, 0.f));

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

bool CompileTitanTileClassify(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    const bool useWave = target.WaveOps && target.SubgroupArithmetic;
    Kernel2D kernel = [useWave](const Var<TitanTileClassifyParams>& params,
                                ImageVar<uint32_t> gbufferC,
                                ImageVar<float> mainDepth,
                                ImageVar<uint32_t> tileMask) {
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
                groupMask.atomic(0u).fetch_or(waveBits);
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
    const SamplerFilter filter = ResolveTitanFilter(filterMode, target.SamplerAnisotropy);
    RasterStageKernel<TitanTranslucentVarying(TitanTranslucentVertexIn, TitanTranslucentVertexParams, BindlessArray, Image<float>)> vs =
        [d3d = target.D3D12](const Var<TitanTranslucentVertexIn>& in,
                             const Var<TitanTranslucentVertexParams>& params,
                             BindlessVar heap,
                             ImageVar<float> lightmap) {
            auto loadMat4 = MakeLoadMat4Callable();
            $uint quadIdx = in.VertexId >> 2u;
            $uint corner = in.VertexId & 3u;
            $uint hotBase = in.Offsets.x + quadIdx * 2u;
            $uint4 h0 = heap.buffer<uint4>(in.Offsets.z).read(hotBase);
            $uint4 h1 = heap.buffer<uint4>(in.Offsets.z).read(hotBase + 1u);
            $uint2 cornerWord = select(
                select(h1.zw(), h1.xy(), corner == 2u),
                select(h0.zw(), h0.xy(), corner == 0u),
                corner < 2u);
            $uint dictIdx = (h0.y >> 16u) | (h0.w & 0xFFFF0000u);
            $uint4 baseCol = make_uint4((h1.y >> 16u) | (h1.w & 0xFFFF0000u));
            $uint4 cold = heap.buffer<uint4>(in.Offsets.z).read(in.Offsets.x + (in.Offsets.y - in.Offsets.x) / 3u * 2u + quadIdx);
            $uint dictBase = in.Offsets.y + dictIdx * 3u;
            $uint4 uvWord = heap.buffer<uint4>(in.Offsets.z).read(dictBase + (corner >> 1u));
            $uint2 uvBits = select(uvWord.zw(), uvWord.xy(), (corner & 1u) == 0u);
            $uint4 tintWord = heap.buffer<uint4>(in.Offsets.z).read(dictBase + 2u);
            $uint packedTint = select(
                select(tintWord.w, tintWord.z, corner == 2u),
                select(tintWord.y, tintWord.x, corner == 0u),
                corner < 2u);

            $float3 localPos = UnpackTitanLocalPos(cornerWord);
            $float3 relPos = make_float3(
                localPos.x + cast<float>(in.Origin.x - params.Camera[0]) - params.Fraction[0],
                localPos.y + cast<float>(in.Origin.y - params.Camera[1]) - params.Fraction[1],
                localPos.z + cast<float>(in.Origin.z - params.Camera[2]) - params.Fraction[2]);
            $float4 clip = loadMat4(params.Projection) * (loadMat4(params.Rotation) * make_float4(relPos, 1.f));
            if (d3d) clip.y = -clip.y;

            $uint packedLight = select(cold.w, cold.z, corner < 2u) >> ((corner & 1u) * 16u);
            $float2 lightUv = make_float2(
                clamp(UnpackByteF(packedLight, 0u) + 0.03125f, 0.03125f, 0.96875f),
                clamp(UnpackByteF(packedLight, 1u) + 0.03125f, 0.03125f, 0.96875f));
            $float4 lm = lightmap.sample(lightUv, 0.f, SamplerFilter::LINEAR_POINT, SamplerAddress::EDGE);
            $float4 color = UnpackRgba8(baseCol.x) * select(make_float4(1.f), UnpackRgba8(packedTint), params.ExtendedColor != 0u) * lm;
            $float xz = relPos.x * relPos.x + relPos.z * relPos.z;
            $float dist = sqrt(xz + relPos.y * relPos.y);

            Var<TitanTranslucentVarying> v;
            v.Position = clip;
            v.Color = color;
            v.Uv = make_float2(as<float>(uvBits.x), as<float>(uvBits.y));
            v.Fog = make_float2(dist, luisa::compute::max(sqrt(xz), abs(relPos.y)));
            v.Visibility = 1.f + (in.Visibility - 1.f) * saturate((dist - 16.f) / 16.f);
            return v;
        };
    if (!hdr) {
        RasterStageKernel<float4(TitanTranslucentVarying, TitanTranslucentPixelParams, Image<float>)> ps =
            [filter](const Var<TitanTranslucentVarying>& in,
                     const Var<TitanTranslucentPixelParams>& params,
                     ImageVar<float> atlas) {
                $float2 dx = ddx(in.Uv);
                $float2 dy = ddy(in.Uv);
                $float4 color = atlas.sample(in.Uv, dx, dy, filter, SamplerAddress::EDGE) * in.Color;
                $if(color.w < params.Cutoff) {
                    raster_discard();
                };
                $float fog0 = saturate((in.Fog.x - params.FogDistances[0]) / luisa::compute::max(1e-5f, params.FogDistances[1] - params.FogDistances[0]));
                $float fog1 = saturate((in.Fog.y - params.FogDistances[2]) / luisa::compute::max(1e-5f, params.FogDistances[3] - params.FogDistances[2]));
                $float fog = luisa::compute::max(fog0, fog1);
                $float3 fogCol = make_float3(params.FogColor[0], params.FogColor[1], params.FogColor[2]);
                $float3 rgb = lerp(color.xyz(), fogCol, fog);
                return make_float4(rgb.x, rgb.y, rgb.z, color.w * in.Visibility);
            };
        return compiler::CompileLuisaRasterKernel<TitanTranslucentSignature>(target, vs, ps, out, error);
    }
    RasterStageKernel<TitanHdrTargetOut(TitanTranslucentVarying, TitanTranslucentPixelParams, Image<float>)> ps =
        [filter](const Var<TitanTranslucentVarying>& in,
                 const Var<TitanTranslucentPixelParams>& params,
                 ImageVar<float> atlas) {
            auto decodeSrgb = MakeDecodeSrgbCallable();
            $float2 dx = ddx(in.Uv);
            $float2 dy = ddy(in.Uv);
            $float4 color = atlas.sample(in.Uv, dx, dy, filter, SamplerAddress::EDGE) * in.Color;
            $if(color.w < params.Cutoff) {
                raster_discard();
            };
            $float fog0 = saturate((in.Fog.x - params.FogDistances[0]) / luisa::compute::max(1e-5f, params.FogDistances[1] - params.FogDistances[0]));
            $float fog1 = saturate((in.Fog.y - params.FogDistances[2]) / luisa::compute::max(1e-5f, params.FogDistances[3] - params.FogDistances[2]));
            $float fog = luisa::compute::max(fog0, fog1);
            $float3 fogCol = make_float3(params.FogColor[0], params.FogColor[1], params.FogColor[2]);
            $float3 rgb = lerp(color.xyz(), fogCol, fog);
            Var<TitanHdrTargetOut> outT;
            outT.Color = make_float4(decodeSrgb(rgb.x), decodeSrgb(rgb.y), decodeSrgb(rgb.z), color.w * in.Visibility);
            outT.Reactive = saturate(color.w);
            return outT;
        };
    return compiler::CompileLuisaRasterKernel<TitanTranslucentSignature>(target, vs, ps, out, error);
}

bool CompileTitanLdrForward(const compiler::LuisaTargetConfig& target, uint32_t filterMode, compiler::LuisaCompiledArtifact& out, std::string& error) {
    const SamplerFilter filter = ResolveTitanFilter(filterMode, target.SamplerAnisotropy);
    RasterStageKernel<TitanTranslucentVarying(TitanLdrVertexIn, TitanTranslucentVertexParams, BindlessArray, Image<float>)> vs =
        [d3d = target.D3D12](const Var<TitanLdrVertexIn>& in,
                             const Var<TitanTranslucentVertexParams>& params,
                             BindlessVar heap,
                             ImageVar<float> lightmap) {
            auto loadMat4 = MakeLoadMat4Callable();
            $uint quadIdx = in.VertexId >> 2u;
            $uint corner = in.VertexId & 3u;
            $uint hotBase = in.Offsets.x + quadIdx * 2u;
            $uint4 h0 = heap.buffer<uint4>(in.Offsets.w).read(hotBase);
            $uint4 h1 = heap.buffer<uint4>(in.Offsets.w).read(hotBase + 1u);
            $uint2 cornerWord = select(
                select(h1.zw(), h1.xy(), corner == 2u),
                select(h0.zw(), h0.xy(), corner == 0u),
                corner < 2u);
            $uint dictIdx = (h0.y >> 16u) | (h0.w & 0xFFFF0000u);
            $uint4 baseCol = make_uint4((h1.y >> 16u) | (h1.w & 0xFFFF0000u));
            $uint4 cold = heap.buffer<uint4>(in.Offsets.w).read(in.Offsets.y + quadIdx);
            $uint dictBase = in.Offsets.z + dictIdx * 3u;
            $uint4 uvWord = heap.buffer<uint4>(in.Offsets.w).read(dictBase + (corner >> 1u));
            $uint2 uvBits = select(uvWord.zw(), uvWord.xy(), (corner & 1u) == 0u);
            $uint4 tintWord = heap.buffer<uint4>(in.Offsets.w).read(dictBase + 2u);
            $uint packedTint = select(
                select(tintWord.w, tintWord.z, corner == 2u),
                select(tintWord.y, tintWord.x, corner == 0u),
                corner < 2u);

            $float3 localPos = UnpackTitanLocalPos(cornerWord);
            $float3 relPos = make_float3(
                localPos.x + cast<float>(in.Origin.x - params.Camera[0]) - params.Fraction[0],
                localPos.y + cast<float>(in.Origin.y - params.Camera[1]) - params.Fraction[1],
                localPos.z + cast<float>(in.Origin.z - params.Camera[2]) - params.Fraction[2]);
            $float4 clip = loadMat4(params.Projection) * (loadMat4(params.Rotation) * make_float4(relPos, 1.f));
            if (d3d) clip.y = -clip.y;

            $uint packedLight = select(cold.w, cold.z, corner < 2u) >> ((corner & 1u) * 16u);
            $float2 lightUv = make_float2(
                clamp(UnpackByteF(packedLight, 0u) + 0.03125f, 0.03125f, 0.96875f),
                clamp(UnpackByteF(packedLight, 1u) + 0.03125f, 0.03125f, 0.96875f));
            $float4 lm = lightmap.sample(lightUv, 0.f, SamplerFilter::LINEAR_POINT, SamplerAddress::EDGE);
            $float4 color = UnpackRgba8(baseCol.x) * select(make_float4(1.f), UnpackRgba8(packedTint), params.ExtendedColor != 0u) * lm;
            $float xz = relPos.x * relPos.x + relPos.z * relPos.z;
            $float dist = sqrt(xz + relPos.y * relPos.y);

            Var<TitanTranslucentVarying> v;
            v.Position = clip;
            v.Color = color;
            v.Uv = make_float2(as<float>(uvBits.x), as<float>(uvBits.y));
            v.Fog = make_float2(dist, luisa::compute::max(sqrt(xz), abs(relPos.y)));
            v.Visibility = 1.f;
            return v;
        };
    RasterStageKernel<float4(TitanTranslucentVarying, TitanTranslucentPixelParams, Image<float>)> ps =
        [filter](const Var<TitanTranslucentVarying>& in,
                 const Var<TitanTranslucentPixelParams>& params,
                 ImageVar<float> atlas) {
            $float2 dx = ddx(in.Uv);
            $float2 dy = ddy(in.Uv);
            $float4 color = atlas.sample(in.Uv, dx, dy, filter, SamplerAddress::EDGE) * in.Color;
            $if(color.w < params.Cutoff) {
                raster_discard();
            };
            $float fog0 = saturate((in.Fog.x - params.FogDistances[0]) / luisa::compute::max(1e-5f, params.FogDistances[1] - params.FogDistances[0]));
            $float fog1 = saturate((in.Fog.y - params.FogDistances[2]) / luisa::compute::max(1e-5f, params.FogDistances[3] - params.FogDistances[2]));
            $float fog = luisa::compute::max(fog0, fog1);
            $float3 fogCol = make_float3(params.FogColor[0], params.FogColor[1], params.FogColor[2]);
            $float3 rgb = lerp(color.xyz(), fogCol, fog);
            return make_float4(rgb.x, rgb.y, rgb.z, color.w);
        };
    return compiler::CompileLuisaRasterKernel<TitanLdrForwardSignature>(target, vs, ps, out, error);
}

bool CompileTitanDepth(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    RasterStageKernel<float4(TitanLdrVertexIn, TitanVisBufferParams, BindlessArray)> vs =
        [d3d = target.D3D12](const Var<TitanLdrVertexIn>& in,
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

compiler::LuisaRasterShaderDesc<TitanRigidGBufferSignature> TitanRigidGBufferShaderDesc(bool cutout) noexcept {
    if (cutout) {
        return {"luciora:titan/rigid_gbuffer_cutout", [](const auto& t, auto& o, auto& e) { return CompileTitanRigidGBuffer(t, true, o, e); }};
    }
    return {"luciora:titan/rigid_gbuffer_opaque", [](const auto& t, auto& o, auto& e) { return CompileTitanRigidGBuffer(t, false, o, e); }};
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

compiler::LuisaRasterShaderDesc<TitanLdrForwardSignature> TitanLdrForwardShaderDesc(uint32_t filterMode) noexcept {
    switch (filterMode) {
        case 0u: return {"luciora:titan/ldr_forward_f0", [](const auto& t, auto& o, auto& e) { return CompileTitanLdrForward(t, 0u, o, e); }};
        case 1u: return {"luciora:titan/ldr_forward_f1", [](const auto& t, auto& o, auto& e) { return CompileTitanLdrForward(t, 1u, o, e); }};
        case 2u: return {"luciora:titan/ldr_forward_f2", [](const auto& t, auto& o, auto& e) { return CompileTitanLdrForward(t, 2u, o, e); }};
        default: return {"luciora:titan/ldr_forward_f3", [](const auto& t, auto& o, auto& e) { return CompileTitanLdrForward(t, 3u, o, e); }};
    }
}

compiler::LuisaRasterShaderDesc<TitanDepthSignature> TitanDepthShaderDesc() noexcept {
    return {"luciora:titan/depth", &CompileTitanDepth};
}

}  // namespace luciora::shaders
