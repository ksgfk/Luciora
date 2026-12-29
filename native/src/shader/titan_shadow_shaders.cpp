#include "shader/titan_shadow_shaders.h"

#include "builtin_shader_common.h"
#include "compiler/luisa_dsl_compile.h"

#include <array>
#include <cmath>
#include <numbers>

namespace luciora::shaders {
namespace {

luisa::compute::Attribute VsmSemantic(const char* name) {
    return luisa::compute::Attribute{name, ""};
}

struct VsmClearVertexIn {
    uint32_t VertexId;
    uint32_t InstanceId;
    [[nodiscard]] static auto luisa_compute_member_attributes() {
        return std::array{VsmSemantic("vertex_id"), VsmSemantic("instance_id")};
    }
};

struct VsmStaticSolidVertexIn {
    luisa::int3 Origin;
    luisa::uint4 Packed;  // HotTexelOffset, DictTexelOffset, PageSlot, PackedPage
    luisa::int2 WorldPage;
    uint32_t VertexId;
    [[nodiscard]] static auto luisa_compute_member_attributes() {
        return std::array{VsmSemantic("position"), VsmSemantic("normal"),
                          VsmSemantic("tangent"), VsmSemantic("vertex_id")};
    }
};

struct VsmDepthVarying {
    luisa::float4 Position;
    luisa::float2 TileLocalUv;
    LUISA_RASTER_VARYING_INTERPOLATION(CENTER_PERSPECTIVE)
};

struct VsmCutoutVarying {
    luisa::float4 Position;
    luisa::float2 TileLocalUv;
    luisa::float2 Uv;
    float Alpha;
    LUISA_RASTER_VARYING_INTERPOLATION(CENTER_PERSPECTIVE, CENTER_PERSPECTIVE, CENTER_PERSPECTIVE)
};

struct VsmRigidSolidVertexIn {
    luisa::float3 LocalPos;
    uint32_t InstanceId;
    [[nodiscard]] static auto luisa_compute_member_attributes() {
        return std::array{VsmSemantic("position"), VsmSemantic("instance_id")};
    }
};

struct VsmRigidVertexIn {
    luisa::float3 LocalPos;
    luisa::float2 LocalUv;
    uint32_t InstanceId;
    [[nodiscard]] static auto luisa_compute_member_attributes() {
        return std::array{VsmSemantic("position"), VsmSemantic("uv0"), VsmSemantic("instance_id")};
    }
};

}  // namespace
}  // namespace luciora::shaders

LUISA_STRUCT(luciora::shaders::TitanVisCutoutPixelParams, PixelSize, Cutoff, UseRgss){};
LUISA_STRUCT(luciora::shaders::TitanVsmUint4, X, Y, Z, W){};
LUISA_STRUCT(luciora::shaders::TitanVsmLightBox, MinX, MinY, MinZ, Pad0, MaxX, MaxY, MaxZ, Pad1){};
LUISA_STRUCT(luciora::shaders::TitanVsmDrawInstance,
             Origin, HotTexelOffset, DictTexelOffset, PageSlot, PackedPage, QuadCount, WorldPageX, WorldPageY, Pad){};
LUISA_STRUCT(luciora::shaders::TitanVsmParams,
             InvProj, InvViewRot, LightRight, LightUp, LightForward,
             AnchorBlock, CascadeCount, CameraRel, ScreenWidth,
             ScreenHeight, StaticAtlasDim, StaticPagesPerAxis, StaticPhysPageCount,
             FullInvalidate, DirtyBoxCount, FrameIndex, SolidCandidateCount,
             CutoutCandidateCount, SolidDrawCap, CutoutDrawCap, InvZSpan,
             ZHalfExtent, DynamicAtlasDim, DynamicPagesPerAxis, Active,
             CascadeOriginSnap, CascadeBounds){};
LUISA_STRUCT(luciora::shaders::TitanVsmClampParams, Index0, Cap0, Index1, Cap1){};
LUISA_STRUCT(luciora::shaders::TitanVsmCullBatchParams, ClusterOffset, ClusterCount, SolidDrawCap, CutoutDrawCap){};
LUISA_STRUCT(luciora::shaders::TitanVsmZeroIndirectParams, SolidDrawCap, CutoutDrawCap, Unconditional, Pad){};
LUISA_STRUCT(luciora::shaders::TitanVsmDynamicBatchParams, InstanceCount, MaxDynPairs, IndexCount, AlphaCutoff){};
LUISA_STRUCT(luciora::shaders::TitanVsmProbeParams, PointCount, Bias, Pad){};
LUISA_STRUCT(luciora::shaders::TitanVsmProbePoint, X, Y, Z, Pad){};
LUISA_STRUCT(luciora::shaders::TitanHmapParams,
             OriginCell, AnchorBlock, SolidCandidateCount, CutoutCandidateCount, FullRebuild,
             BatchClusterOffset, BatchClusterCount, Pad){};
LUISA_STRUCT(luciora::shaders::TitanShadowResolveParams,
             Proj, LightDirCam, EnableVsm, EnablePcss, EnableContactShadows,
             EnableHorizonShadows, VsmOuterRadius,
             HmapOriginCell, HmapAnchorBlock, HmapCameraRel){};
LUISA_STRUCT(luciora::shaders::VsmClearVertexIn, VertexId, InstanceId){};
LUISA_STRUCT(luciora::shaders::VsmStaticSolidVertexIn, Origin, Packed, WorldPage, VertexId){};
LUISA_STRUCT(luciora::shaders::VsmDepthVarying, Position, TileLocalUv){};
LUISA_STRUCT(luciora::shaders::VsmCutoutVarying, Position, TileLocalUv, Uv, Alpha){};
LUISA_STRUCT(luciora::shaders::VsmRigidSolidVertexIn, LocalPos, InstanceId){};
LUISA_STRUCT(luciora::shaders::VsmRigidVertexIn, LocalPos, LocalUv, InstanceId){};

namespace luciora::shaders {
namespace {

using namespace luisa::compute;  // NOLINT(google-build-using-namespace)

constexpr float kClusterQuantPad = 1.0f / 1024.0f;
constexpr uint32_t kInvalidOwner = 0xFFFFFFFFu;
constexpr uint32_t kDynBitsMask = kTitanVsmPageDynamicMask << kTitanVsmPageDynamicShift;
constexpr float kPi = std::numbers::pi_v<float>;
constexpr float kGoldenAngle = 2.39996322972865332f;
constexpr float kCascadeBlendStart = 0.85f;
constexpr float kCascadeBlendInvSpan = 1.0f / (1.0f - kCascadeBlendStart);
constexpr float kCascadeMarkMargin = 0.04f;
constexpr float kHaloPageMargin = 0.43f;  // Covers max 0.40 page PCSS radius + normal bias across borders.
// Physical 0.53 deg full solar angular diameter: 2 * tan(0.53 deg / 2) = 0.00925.
constexpr float kSunAngularDiameterRatio = 0.00925f;
constexpr float kOct8NormalQuantMargin = 0.006f;

Var<TitanVsmUint4> MakeVsmUint4(const UInt& x, const UInt& y, const UInt& z, const UInt& w) {
    Var<TitanVsmUint4> v;
    v.X = x;
    v.Y = y;
    v.Z = z;
    v.W = w;
    return v;
}

Float UnpackByteF(const UInt& value, uint32_t lane) {
    return cast<float>((value >> (8u * lane)) & 255u) * (1.f / 255.f);
}

Float3 UnpackTitanLocalPos(const UInt2& cornerWord) {
    return make_float3(
        cast<float>(cornerWord.x & 65535u) * (1.f / 2048.f) - 8.f,
        cast<float>(cornerWord.x >> 16u) * (1.f / 2048.f) - 8.f,
        cast<float>(cornerWord.y & 65535u) * (1.f / 2048.f) - 8.f);
}

void ReadCascadeOriginAndSnap(const Var<TitanVsmParams>& params,
                              const UInt& c,
                              Int& originX,
                              Int& originY,
                              Int& zSnap) {
    originX = 0;
    originY = 0;
    zSnap = 0;
    for (uint32_t i = 0u; i < kTitanVsmMaxCascades; ++i) {
        $if(c == i) {
            originX = params.CascadeOriginSnap[i * 4u + 0u];
            originY = params.CascadeOriginSnap[i * 4u + 1u];
            zSnap = params.CascadeOriginSnap[i * 4u + 2u];
        };
    }
}

void ReadCascadeBounds(const Var<TitanVsmParams>& params,
                       const UInt& c,
                       Float& pageSize,
                       Float& invPageSize,
                       Float& radius,
                       Float& zOrigin) {
    pageSize = 2.f;
    invPageSize = 0.5f;
    radius = 16.f;
    zOrigin = 0.f;
    for (uint32_t i = 0u; i < kTitanVsmMaxCascades; ++i) {
        $if(c == i) {
            pageSize = params.CascadeBounds[i * 4u + 0u];
            invPageSize = params.CascadeBounds[i * 4u + 1u];
            radius = params.CascadeBounds[i * 4u + 2u];
            zOrigin = params.CascadeBounds[i * 4u + 3u];
        };
    }
}

void ProjectAabbToLightSpace(const Float3& bMin,
                             const Float3& bMax,
                             const Float3& right,
                             const Float3& up,
                             const Float3& fwd,
                             Float3& outMin,
                             Float3& outMax) {
    outMin = make_float3(1e30f);
    outMax = make_float3(-1e30f);
    for (uint32_t corner = 0u; corner < 8u; ++corner) {
        $float3 p = make_float3(
            (corner & 1u) != 0u ? bMax.x : bMin.x,
            (corner & 2u) != 0u ? bMax.y : bMin.y,
            (corner & 4u) != 0u ? bMax.z : bMin.z);
        $float3 lp = make_float3(dot(p, right), dot(p, up), dot(p, fwd));
        outMin = luisa::compute::min(outMin, lp);
        outMax = luisa::compute::max(outMax, lp);
    }
}

void ToroidalWorldPage(const Int& originX,
                       const Int& originY,
                       const UInt& tx,
                       const UInt& ty,
                       Int& worldX,
                       Int& worldY) {
    $uint lx = (tx - (as<uint32_t>(originX) & 15u)) & 15u;
    $uint ly = (ty - (as<uint32_t>(originY) & 15u)) & 15u;
    worldX = originX + cast<int32_t>(lx);
    worldY = originY + cast<int32_t>(ly);
}

// Clamp in float domain before flooring to int32_t so extreme world coords or NaN cannot trigger UB.
Int SafePageFloor(const Float& scaledCoord, const Int& origin) {
    $float lo = cast<float>(origin) - 2.f;
    $float hi = cast<float>(origin + 16) + 2.f;
    $float safe = select(lo, luisa::compute::min(scaledCoord, hi), scaledCoord >= lo);
    return cast<int32_t>(floor(safe));
}

// Single-tap Reverse-Z hard shadow evaluation across static + dynamic VSM atlases.
// Returns 1.0 (lit), 0.0 (shadowed), or -1.0 (out of cascades or page not resident).
Float SampleVsmShadowHard(const Var<TitanVsmParams>& params,
                          const Float3& anchorRelPos,
                          const Float& bias,
                          const BufferVar<uint32_t>& pageTable,
                          const ImageVar<float>& staticAtlas,
                          const ImageVar<float>& dynamicAtlas) {
    $float3 right = make_float3(params.LightRight[0], params.LightRight[1], params.LightRight[2]);
    $float3 up = make_float3(params.LightUp[0], params.LightUp[1], params.LightUp[2]);
    $float3 fwd = make_float3(params.LightForward[0], params.LightForward[1], params.LightForward[2]);
    $float lx = dot(anchorRelPos, right);
    $float ly = dot(anchorRelPos, up);
    $float lz = dot(anchorRelPos, fwd);

    $float result = -1.f;
    $bool resolved = false;
    for (uint32_t c = 0u; c < kTitanVsmMaxCascades; ++c) {
        $if((!resolved) & (c < params.CascadeCount)) {
            $int originX = params.CascadeOriginSnap[c * 4u + 0u];
            $int originY = params.CascadeOriginSnap[c * 4u + 1u];
            $float pageSize = params.CascadeBounds[c * 4u + 0u];
            $float invPageSize = params.CascadeBounds[c * 4u + 1u];
            $float zOrigin = params.CascadeBounds[c * 4u + 3u];
            $float fx = lx * invPageSize;
            $float fy = ly * invPageSize;
            $int wx = SafePageFloor(fx, originX);
            $int wy = SafePageFloor(fy, originY);
            $bool inside = (wx >= originX) & (wx < originX + 16) &
                           (wy >= originY) & (wy < originY + 16) &
                           (abs(lz - zOrigin) <= params.ZHalfExtent);
            $if(inside) {
                $uint tx = as<uint32_t>(wx) & 15u;
                $uint ty = as<uint32_t>(wy) & 15u;
                $uint vPage = c * kTitanVsmPagesPerCascade + ty * kTitanVsmGridDim + tx;
                $uint entry = pageTable.read(vPage);
                $if((entry & kTitanVsmPageResidentClean) != 0u) {
                    $float tileU = (lx - cast<float>(wx) * pageSize) * invPageSize;
                    $float tileV = (ly - cast<float>(wy) * pageSize) * invPageSize;
                    $uint texX = clamp(cast<uint32_t>(floor(tileU * float(kTitanVsmPageTexels))), 0u, kTitanVsmPageTexels - 1u);
                    $uint texY = clamp(cast<uint32_t>(floor(tileV * float(kTitanVsmPageTexels))), 0u, kTitanVsmPageTexels - 1u);
                    $uint phys = (entry >> kTitanVsmPageStaticShift) & kTitanVsmPageStaticMask;
                    $uint px = phys & (params.StaticPagesPerAxis - 1u);
                    $uint py = phys / params.StaticPagesPerAxis;
                    $float staticZ = staticAtlas.read(make_uint2(px * kTitanVsmPageTexels + texX,
                                                                 py * kTitanVsmPageTexels + texY))
                                         .x;
                    $float dynZ = 0.f;
                    $uint dynPlusOne = (entry >> kTitanVsmPageDynamicShift) & kTitanVsmPageDynamicMask;
                    $if(dynPlusOne != 0u) {
                        $uint dynSlot = dynPlusOne - 1u;
                        $uint dpx = dynSlot & (kTitanVsmDynAtlasPagesX - 1u);
                        $uint dpy = dynSlot / kTitanVsmDynAtlasPagesX;
                        dynZ = dynamicAtlas.read(make_uint2(dpx * kTitanVsmPageTexels + texX,
                                                            dpy * kTitanVsmPageTexels + texY))
                                   .x;
                    };
                    $float occluderZ = luisa::compute::max(staticZ, dynZ);
                    $float receiverZ = 0.5f - (lz - zOrigin) * params.InvZSpan;
                    result = select(0.f, 1.f, (occluderZ <= 0.f) | (receiverZ + bias >= occluderZ));
                    resolved = true;
                };
            };
        };
    }
    return result;
}

bool CompileTitanVsmInvalidate(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel1D kernel = [](const Var<TitanVsmParams>& params,
                         BufferVar<TitanVsmLightBox> dirtyBoxes,
                         BufferVar<uint32_t> pageTable,
                         BufferVar<TitanVsmUint4> pageMeta,
                         BufferVar<TitanVsmUint4> physMeta,
                         BufferVar<uint32_t> pageRequestFlags,
                         BufferVar<uint32_t> dirtyPageBitset) {
        set_block_size(64u);
        $uint vPage = dispatch_id().x;
        $if(vPage < kTitanVsmMaxVirtualPages) {
            pageRequestFlags.write(vPage, 0u);
            $if(vPage < kTitanVsmDirtyBitsetWords) {
                dirtyPageBitset.write(vPage, 0u);
            };
            $uint c = vPage >> 8u;
            $uint local = vPage & 255u;
            $uint tx = local & 15u;
            $uint ty = local >> 4u;

            $if((params.FullInvalidate & kTitanVsmInvalidateFull) != 0u) {
                pageTable.write(vPage, 0u);
                physMeta.write(vPage, MakeVsmUint4(kInvalidOwner, 0u, 0u, 0u));
                $if(c < params.CascadeCount) {
                    $int originX = 0;
                    $int originY = 0;
                    $int zSnap = 0;
                    ReadCascadeOriginAndSnap(params, c, originX, originY, zSnap);
                    $int wx = 0;
                    $int wy = 0;
                    ToroidalWorldPage(originX, originY, tx, ty, wx, wy);
                    pageMeta.write(vPage, MakeVsmUint4(as<uint32_t>(wx), as<uint32_t>(wy), as<uint32_t>(zSnap), 1u));
                }
                $else {
                    pageMeta.write(vPage, MakeVsmUint4(0u, 0u, 0u, 0u));
                };
            }
            $else {
                $if(c < params.CascadeCount) {
                    $int originX = 0;
                    $int originY = 0;
                    $int zSnap = 0;
                    ReadCascadeOriginAndSnap(params, c, originX, originY, zSnap);
                    $float pageSize = 2.f;
                    $float invPageSize = 0.5f;
                    $float radius = 16.f;
                    $float zOrigin = 0.f;
                    ReadCascadeBounds(params, c, pageSize, invPageSize, radius, zOrigin);
                    $int wx = 0;
                    $int wy = 0;
                    ToroidalWorldPage(originX, originY, tx, ty, wx, wy);

                    Var<TitanVsmUint4> meta = pageMeta.read(vPage);
                    $uint entry = pageTable.read(vPage) & (~kDynBitsMask);
                    $bool mismatch = (meta.W == 0u) |
                                     (meta.X != as<uint32_t>(wx)) |
                                     (meta.Y != as<uint32_t>(wy)) |
                                     (meta.Z != as<uint32_t>(zSnap));
                    $if(mismatch) {
                        $if((entry & kTitanVsmPageHasStatic) != 0u) {
                            $uint oldPhys = (entry >> kTitanVsmPageStaticShift) & kTitanVsmPageStaticMask;
                            $if((oldPhys < params.StaticPhysPageCount) & (physMeta.read(oldPhys).X == vPage)) {
                                physMeta.write(oldPhys, MakeVsmUint4(kInvalidOwner, 0u, 0u, 0u));
                            };
                        };
                        pageTable.write(vPage, 0u);
                        pageMeta.write(vPage, MakeVsmUint4(as<uint32_t>(wx), as<uint32_t>(wy), as<uint32_t>(zSnap), 1u));
                    }
                    $else {
                        $if((entry & kTitanVsmPageHasStatic) != 0u) {
                            $bool hitDirty = ((params.FullInvalidate & kTitanVsmInvalidateCutout) != 0u) &
                                             ((entry & kTitanVsmPageHasCutout) != 0u);
                            $if((!hitDirty) & (params.DirtyBoxCount != 0u)) {
                                $float pMinX = cast<float>(wx) * pageSize;
                                $float pMaxX = pMinX + pageSize;
                                $float pMinY = cast<float>(wy) * pageSize;
                                $float pMaxY = pMinY + pageSize;
                                $float pMinZ = zOrigin - params.ZHalfExtent;
                                $float pMaxZ = zOrigin + params.ZHalfExtent;
                                for (const auto& i : dynamic_range(params.DirtyBoxCount)) {
                                    Var<TitanVsmLightBox> box = dirtyBoxes.read(i);
                                    $bool ov = (box.MaxX >= pMinX) & (box.MinX <= pMaxX) &
                                               (box.MaxY >= pMinY) & (box.MinY <= pMaxY) &
                                               (box.MaxZ >= pMinZ) & (box.MinZ <= pMaxZ);
                                    hitDirty = hitDirty | ov;
                                }
                            };
                            $if(hitDirty) {
                                entry = (entry & (~(kTitanVsmPageResidentClean | kTitanVsmPageHasCutout))) |
                                        kTitanVsmPageDirty;
                            };
                        };
                        pageTable.write(vPage, entry);
                    };
                };
            };
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanVsmInvalidateSignature>(target, kernel, out, error);
}

void MarkPageWithHalo(const UInt& c,
                      const Int& originX,
                      const Int& originY,
                      const Float& fx,
                      const Float& fy,
                      const Int& wx,
                      const Int& wy,
                      BufferVar<uint32_t>& pageRequestFlags) {
    $uint tx = as<uint32_t>(wx) & 15u;
    $uint ty = as<uint32_t>(wy) & 15u;
    $uint vPage = c * kTitanVsmPagesPerCascade + ty * kTitanVsmGridDim + tx;
    pageRequestFlags.atomic(vPage).fetch_or(kTitanVsmReqPrimaryStatic);

    $float localU = fx - cast<float>(wx);
    $float localV = fy - cast<float>(wy);
    $int dx = select(select(0, 1, localU > (1.f - kHaloPageMargin)), -1, localU < kHaloPageMargin);
    $int dy = select(select(0, 1, localV > (1.f - kHaloPageMargin)), -1, localV < kHaloPageMargin);

    $if(dx != 0) {
        $int nx = wx + dx;
        $if((nx >= originX) & (nx < originX + 16)) {
            $uint ntx = as<uint32_t>(nx) & 15u;
            $uint nv = c * kTitanVsmPagesPerCascade + ty * kTitanVsmGridDim + ntx;
            pageRequestFlags.atomic(nv).fetch_or(kTitanVsmReqHaloStatic);
        };
    };
    $if(dy != 0) {
        $int ny = wy + dy;
        $if((ny >= originY) & (ny < originY + 16)) {
            $uint nty = as<uint32_t>(ny) & 15u;
            $uint nv = c * kTitanVsmPagesPerCascade + nty * kTitanVsmGridDim + tx;
            pageRequestFlags.atomic(nv).fetch_or(kTitanVsmReqHaloStatic);
        };
    };
    $if((dx != 0) & (dy != 0)) {
        $int nx = wx + dx;
        $int ny = wy + dy;
        $if((nx >= originX) & (nx < originX + 16) & (ny >= originY) & (ny < originY + 16)) {
            $uint ntx = as<uint32_t>(nx) & 15u;
            $uint nty = as<uint32_t>(ny) & 15u;
            $uint nv = c * kTitanVsmPagesPerCascade + nty * kTitanVsmGridDim + ntx;
            pageRequestFlags.atomic(nv).fetch_or(kTitanVsmReqHaloStatic);
        };
    };
}

bool CompileTitanVsmMarkPages(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel2D kernel = [](const Var<TitanVsmParams>& params,
                         ImageVar<float> mainDepth,
                         BufferVar<uint32_t> pageRequestFlags) {
        set_block_size(8u, 8u, 1u);
        auto loadMat4 = MakeLoadMat4Callable();
        $uint2 px = dispatch_id().xy();
        $if((px.x < params.ScreenWidth) & (px.y < params.ScreenHeight)) {
            $float depth = mainDepth.read(px).x;
            $if(depth > 0.f) {
                $float2 uv = (make_float2(px) + 0.5f) /
                             make_float2(cast<float>(params.ScreenWidth), cast<float>(params.ScreenHeight));
                $float2 ndc = uv * 2.f - 1.f;
                $float4 viewH = loadMat4(params.InvProj) * make_float4(ndc.x, ndc.y, depth, 1.f);
                $if(abs(viewH.w) > 1e-6f) {
                    $float3 viewPos = viewH.xyz() / viewH.w;
                    $float3 camRelPos = (loadMat4(params.InvViewRot) * make_float4(viewPos, 0.f)).xyz();
                    $float3 p = camRelPos + make_float3(params.CameraRel[0], params.CameraRel[1], params.CameraRel[2]);
                    $float3 right = make_float3(params.LightRight[0], params.LightRight[1], params.LightRight[2]);
                    $float3 up = make_float3(params.LightUp[0], params.LightUp[1], params.LightUp[2]);
                    $float3 fwd = make_float3(params.LightForward[0], params.LightForward[1], params.LightForward[2]);
                    $float lx = dot(p, right);
                    $float ly = dot(p, up);
                    $float lz = dot(p, fwd);

                    $bool found = false;
                    $bool markNext = false;
                    $uint nextCascade = 0u;
                    for (uint32_t c = 0u; c < kTitanVsmMaxCascades; ++c) {
                        $if((!found) & (c < params.CascadeCount)) {
                            $int originX = params.CascadeOriginSnap[c * 4u + 0u];
                            $int originY = params.CascadeOriginSnap[c * 4u + 1u];
                            $float invPageSize = params.CascadeBounds[c * 4u + 1u];
                            $float zOrigin = params.CascadeBounds[c * 4u + 3u];
                            $float fx = lx * invPageSize;
                            $float fy = ly * invPageSize;
                            $int wx = SafePageFloor(fx, originX);
                            $int wy = SafePageFloor(fy, originY);
                            $bool inside = (wx >= originX) & (wx < originX + 16) &
                                           (wy >= originY) & (wy < originY + 16) &
                                           (abs(lz - zOrigin) <= params.ZHalfExtent);
                            $if(inside) {
                                MarkPageWithHalo(c, originX, originY, fx, fy, wx, wy, pageRequestFlags);
                                $float u = (fx - cast<float>(originX)) * (1.f / 16.f);
                                $float v = (fy - cast<float>(originY)) * (1.f / 16.f);
                                $float normDist = luisa::compute::max(abs(u - 0.5f), abs(v - 0.5f)) * 2.f;
                                markNext = (normDist > (kCascadeBlendStart - kCascadeMarkMargin)) & (c + 1u < params.CascadeCount);
                                nextCascade = c + 1u;
                                found = true;
                            };
                        };
                    }
                    $if(markNext) {
                        $int originX = 0;
                        $int originY = 0;
                        $int zSnap = 0;
                        ReadCascadeOriginAndSnap(params, nextCascade, originX, originY, zSnap);
                        $float pageSize = 2.f;
                        $float invPageSize = 0.5f;
                        $float radius = 16.f;
                        $float zOrigin = 0.f;
                        ReadCascadeBounds(params, nextCascade, pageSize, invPageSize, radius, zOrigin);
                        $float fx = lx * invPageSize;
                        $float fy = ly * invPageSize;
                        $int wx = SafePageFloor(fx, originX);
                        $int wy = SafePageFloor(fy, originY);
                        $bool insideNext = (wx >= originX) & (wx < originX + 16) &
                                           (wy >= originY) & (wy < originY + 16) &
                                           (abs(lz - zOrigin) <= params.ZHalfExtent);
                        $if(insideNext) {
                            MarkPageWithHalo(nextCascade, originX, originY, fx, fy, wx, wy, pageRequestFlags);
                        };
                    };
                };
            };
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanVsmMarkPagesSignature>(target, kernel, out, error);
}

bool CompileTitanVsmMarkRigid(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel1D kernel = [](const Var<TitanVsmParams>& params,
                         const Var<TitanVsmDynamicBatchParams>& batch,
                         ByteBufferVar instances,
                         BufferVar<uint32_t> pageRequestFlags) {
        set_block_size(64u);
        $uint instIdx = dispatch_id().x;
        $if(instIdx < batch.InstanceCount) {
            $uint base = instIdx * 192u;
            $float3 rawMin = make_float3(instances.read<float>(base + 152u),
                                         instances.read<float>(base + 156u),
                                         instances.read<float>(base + 160u));
            $float3 rawMax = make_float3(instances.read<float>(base + 164u),
                                         instances.read<float>(base + 168u),
                                         instances.read<float>(base + 172u));
            $bool validBox = (rawMax.x >= rawMin.x) & (rawMax.y >= rawMin.y) & (rawMax.z >= rawMin.z);
            $if(validBox) {
                $float3 camRel = make_float3(params.CameraRel[0], params.CameraRel[1], params.CameraRel[2]);
                $float3 right = make_float3(params.LightRight[0], params.LightRight[1], params.LightRight[2]);
                $float3 up = make_float3(params.LightUp[0], params.LightUp[1], params.LightUp[2]);
                $float3 fwd = make_float3(params.LightForward[0], params.LightForward[1], params.LightForward[2]);
                $float3 lMin = make_float3(0.f);
                $float3 lMax = make_float3(0.f);
                ProjectAabbToLightSpace(rawMin + camRel, rawMax + camRel, right, up, fwd, lMin, lMax);
                for (uint32_t c = 0u; c < kTitanVsmMaxCascades; ++c) {
                    $if(c < params.CascadeCount) {
                        $int originX = params.CascadeOriginSnap[c * 4u + 0u];
                        $int originY = params.CascadeOriginSnap[c * 4u + 1u];
                        $float invPageSize = params.CascadeBounds[c * 4u + 1u];
                        $float zOrigin = params.CascadeBounds[c * 4u + 3u];
                        $if((lMax.z >= zOrigin - params.ZHalfExtent) & (lMin.z <= zOrigin + params.ZHalfExtent)) {
                            $int gxMin = luisa::compute::max(SafePageFloor(lMin.x * invPageSize, originX), originX);
                            $int gxMax = luisa::compute::min(SafePageFloor(lMax.x * invPageSize, originX), originX + 15);
                            $int gyMin = luisa::compute::max(SafePageFloor(lMin.y * invPageSize, originY), originY);
                            $int gyMax = luisa::compute::min(SafePageFloor(lMax.y * invPageSize, originY), originY + 15);
                            $if((gxMin <= gxMax) & (gyMin <= gyMax)) {
                                $uint spanX = cast<uint32_t>(gxMax - gxMin + 1);
                                $uint spanY = cast<uint32_t>(gyMax - gyMin + 1);
                                for (const auto& dy : dynamic_range(spanY)) {
                                    $uint ty = as<uint32_t>(gyMin + cast<int32_t>(dy)) & 15u;
                                    for (const auto& dx : dynamic_range(spanX)) {
                                        $uint tx = as<uint32_t>(gxMin + cast<int32_t>(dx)) & 15u;
                                        $uint vPage = c * kTitanVsmPagesPerCascade + ty * kTitanVsmGridDim + tx;
                                        pageRequestFlags.atomic(vPage).fetch_or(2u);
                                    }
                                }
                            };
                        };
                    };
                }
            };
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanVsmMarkRigidSignature>(target, kernel, out, error);
}

bool CompileTitanVsmAlloc(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel1D kernel = [](const Var<TitanVsmParams>& params,
                         BufferVar<uint32_t> pageRequestFlags,
                         BufferVar<uint32_t> pageTable,
                         BufferVar<TitanVsmUint4> physMeta,
                         BufferVar<uint32_t> dirtyPageBitset,
                         BufferVar<uint32_t> dirtyStaticPages,
                         BufferVar<uint32_t> activeDynamicPages,
                         BufferVar<uint32_t> clearIndirectArgs,
                         BufferVar<uint32_t> vsmStats) {
        set_block_size(256u, 1u, 1u);
        Shared<uint32_t> freeList{kTitanVsmMaxVirtualPages};
        Shared<uint32_t> haloEvictList{kTitanVsmMaxVirtualPages};
        // [0]=freeCount, [1]=freeHead, [2]=dirtyCount, [3]=dynCount,
        // [4]=reqCount, [5]=hitCount, [6]=haloEvictCount, [7]=haloEvictHead
        Shared<uint32_t> counters{8u};

        $uint tid = thread_id().x;
        $if(tid < 8u) {
            counters[tid] = 0u;
        };
        sync_block();

        // Round 1: unowned physical pages.
        for (uint32_t k = 0u; k < 4u; ++k) {
            $uint phys = tid + k * 256u;
            $if(phys < params.StaticPhysPageCount) {
                $if(physMeta.read(phys).X == kInvalidOwner) {
                    $uint dst = counters.atomic(0u).fetch_add(1u);
                    freeList[dst] = phys;
                };
            };
        }
        sync_block();

        // Round 2: cached physical pages. Completely unrequested pages go to freeList;
        // halo-only cached pages go to haloEvictList so primary pages can steal them strictly
        // after freeList is exhausted without racing against Pass B.
        for (uint32_t k = 0u; k < 4u; ++k) {
            $uint phys = tid + k * 256u;
            $if(phys < params.StaticPhysPageCount) {
                $uint owner = physMeta.read(phys).X;
                $if(owner != kInvalidOwner) {
                    $uint reqFlags = select(0u, pageRequestFlags.read(owner), owner < kTitanVsmMaxVirtualPages);
                    $if((reqFlags & (kTitanVsmReqPrimaryStatic | kTitanVsmReqHaloStatic)) == 0u) {
                        $uint dst = counters.atomic(0u).fetch_add(1u);
                        freeList[dst] = phys;
                    }
                    $elif((reqFlags & kTitanVsmReqPrimaryStatic) == 0u) {
                        $uint dst = counters.atomic(6u).fetch_add(1u);
                        haloEvictList[dst] = phys;
                    };
                };
            };
        }
        sync_block();

        $uint totalFree = counters[0u];
        $uint totalHaloEvict = counters[6u];

        // Pass A: assign/reuse static physical pages for PRIMARY requested pages first.
        for (uint32_t k = 0u; k < 4u; ++k) {
            $uint vPage = tid + k * 256u;
            $uint reqFlags = pageRequestFlags.read(vPage);
            $if((reqFlags & kTitanVsmReqPrimaryStatic) != 0u) {
                counters.atomic(4u).fetch_add(1u);
                $uint entry = pageTable.read(vPage);
                $bool hasStatic = false;
                $uint phys = 0u;
                $bool isNewOrDirty = false;
                $if((entry & kTitanVsmPageHasStatic) != 0u) {
                    hasStatic = true;
                    phys = (entry >> kTitanVsmPageStaticShift) & kTitanVsmPageStaticMask;
                    isNewOrDirty = (entry & kTitanVsmPageDirty) != 0u;
                }
                $else {
                    $uint head = counters.atomic(1u).fetch_add(1u);
                    $if(head < totalFree) {
                        hasStatic = true;
                        phys = freeList[head];
                        $uint oldOwner = physMeta.read(phys).X;
                        $if((oldOwner != kInvalidOwner) & (oldOwner < kTitanVsmMaxVirtualPages)) {
                            pageTable.write(oldOwner, 0u);
                        };
                        isNewOrDirty = true;
                    }
                    $else {
                        $uint eHead = counters.atomic(7u).fetch_add(1u);
                        $if(eHead < totalHaloEvict) {
                            hasStatic = true;
                            phys = haloEvictList[eHead];
                            $uint oldOwner = physMeta.read(phys).X;
                            $if((oldOwner != kInvalidOwner) & (oldOwner < kTitanVsmMaxVirtualPages)) {
                                pageTable.write(oldOwner, 0u);
                            };
                            isNewOrDirty = true;
                        };
                    };
                };

                $if(hasStatic) {
                    $uint dynBits = 0u;
                    $if((reqFlags & kTitanVsmReqDynamic) != 0u) {
                        $uint dynSlot = counters.atomic(3u).fetch_add(1u);
                        $if(dynSlot < kTitanVsmMaxDynamicPages) {
                            activeDynamicPages.write(dynSlot, vPage);
                            dynBits = (dynSlot + 1u) << kTitanVsmPageDynamicShift;
                        };
                    };
                    $if(isNewOrDirty) {
                        $uint dSlot = counters.atomic(2u).fetch_add(1u);
                        dirtyStaticPages.write(dSlot, phys);
                        dirtyPageBitset.atomic(vPage >> 5u).fetch_or(1u << (vPage & 31u));
                    }
                    $else {
                        counters.atomic(5u).fetch_add(1u);
                    };
                    physMeta.write(phys, MakeVsmUint4(vPage, params.FrameIndex, 0u, 0u));
                    $uint keepCutout = select(entry & kTitanVsmPageHasCutout, 0u, isNewOrDirty);
                    pageTable.write(vPage, kTitanVsmPageHasStatic | kTitanVsmPageResidentClean | keepCutout |
                                               (phys << kTitanVsmPageStaticShift) | dynBits);
                }
                $else {
                    pageTable.write(vPage, 0u);
                };
            };
        }
        sync_block();

        // Pass B: allocate/keep HALO-ONLY pages strictly from remaining freeList slots.
        // Any halo page stolen in Pass A already had its pageTable entry cleared before sync_block().
        for (uint32_t k = 0u; k < 4u; ++k) {
            $uint vPage = tid + k * 256u;
            $uint reqFlags = pageRequestFlags.read(vPage);
            $if(((reqFlags & kTitanVsmReqPrimaryStatic) == 0u) &
                ((reqFlags & kTitanVsmReqHaloStatic) != 0u)) {
                counters.atomic(4u).fetch_add(1u);
                $uint entry = pageTable.read(vPage);
                $bool hasStatic = false;
                $uint phys = 0u;
                $bool isNewOrDirty = false;
                $if((entry & kTitanVsmPageHasStatic) != 0u) {
                    hasStatic = true;
                    phys = (entry >> kTitanVsmPageStaticShift) & kTitanVsmPageStaticMask;
                    isNewOrDirty = (entry & kTitanVsmPageDirty) != 0u;
                }
                $else {
                    $uint head = counters.atomic(1u).fetch_add(1u);
                    $if(head < totalFree) {
                        hasStatic = true;
                        phys = freeList[head];
                        $uint oldOwner = physMeta.read(phys).X;
                        $if((oldOwner != kInvalidOwner) & (oldOwner < kTitanVsmMaxVirtualPages)) {
                            pageTable.write(oldOwner, 0u);
                        };
                        isNewOrDirty = true;
                    };
                };

                $if(hasStatic) {
                    $uint dynBits = 0u;
                    $if((reqFlags & kTitanVsmReqDynamic) != 0u) {
                        $uint dynSlot = counters.atomic(3u).fetch_add(1u);
                        $if(dynSlot < kTitanVsmMaxDynamicPages) {
                            activeDynamicPages.write(dynSlot, vPage);
                            dynBits = (dynSlot + 1u) << kTitanVsmPageDynamicShift;
                        };
                    };
                    $if(isNewOrDirty) {
                        $uint dSlot = counters.atomic(2u).fetch_add(1u);
                        dirtyStaticPages.write(dSlot, phys);
                        dirtyPageBitset.atomic(vPage >> 5u).fetch_or(1u << (vPage & 31u));
                    }
                    $else {
                        counters.atomic(5u).fetch_add(1u);
                    };
                    physMeta.write(phys, MakeVsmUint4(vPage, params.FrameIndex, 0u, 0u));
                    $uint keepCutout = select(entry & kTitanVsmPageHasCutout, 0u, isNewOrDirty);
                    pageTable.write(vPage, kTitanVsmPageHasStatic | kTitanVsmPageResidentClean | keepCutout |
                                               (phys << kTitanVsmPageStaticShift) | dynBits);
                }
                $else {
                    pageTable.write(vPage, 0u);
                };
            };
        }
        sync_block();

        $if(tid == 0u) {
            $uint req = counters[4u];
            $uint hit = counters[5u];
            $uint dirty = counters[2u];
            $uint dyn = luisa::compute::min(counters[3u], kTitanVsmMaxDynamicPages);
            clearIndirectArgs.write(0u, 6u);
            clearIndirectArgs.write(1u, dirty);
            clearIndirectArgs.write(2u, 0u);
            clearIndirectArgs.write(3u, 0u);
            clearIndirectArgs.write(4u, 0u);
            vsmStats.write(0u, req);
            vsmStats.write(1u, hit);
            vsmStats.write(2u, dirty);
            vsmStats.write(3u, dyn);
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanVsmAllocSignature>(target, kernel, out, error);
}

bool CompileTitanVsmClear(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    RasterStageKernel<float4(VsmClearVertexIn, TitanVsmParams, Buffer<uint32_t>)> vs =
        [d3d = target.D3D12](const Var<VsmClearVertexIn>& in,
                             const Var<TitanVsmParams>& params,
                             BufferVar<uint32_t> dirtyStaticPages) {
            $uint phys = dirtyStaticPages.read(in.InstanceId);
            $uint px = phys & (params.StaticPagesPerAxis - 1u);
            $uint py = phys / params.StaticPagesPerAxis;
            $float localU = select(0.f, 1.f, (in.VertexId == 1u) | (in.VertexId == 2u));
            $float localV = select(0.f, 1.f, in.VertexId >= 2u);
            $float invTiles = 1.f / cast<float>(params.StaticPagesPerAxis);
            $float atlasU = (cast<float>(px) + localU) * invTiles;
            $float atlasV = (cast<float>(py) + localV) * invTiles;
            $float4 clip = make_float4(atlasU * 2.f - 1.f, atlasV * 2.f - 1.f, 0.f, 1.f);
            if (d3d) clip.y = -clip.y;
            return clip;
        };
    RasterStageKernel<void(float4)> ps = [](const Var<float4>&) {};
    return compiler::CompileLuisaRasterKernel<TitanVsmClearSignature>(target, vs, ps, out, error);
}

bool CompileTitanVsmCull360(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel1D kernel = [](const Var<TitanVsmParams>& params,
                         const Var<TitanVsmCullBatchParams>& batch,
                         BindlessVar heap,
                         BufferVar<TitanClusterInstanceData> candidateClusters,
                         BufferVar<uint32_t> pageTable,
                         BufferVar<uint32_t> dirtyPageBitset,
                         BufferVar<uint32_t> vsmStats,
                         BufferVar<TitanVsmDrawInstance> outDraws,
                         BufferVar<uint32_t> outIndirectWords,
                         BufferVar<uint32_t> outCounts) {
        set_block_size(64u);
        $uint dirtyTotal = vsmStats.read(2u);
        $uint localIdx = dispatch_id().x;
        $uint globalIdx = batch.ClusterOffset + localIdx;
        $uint totalCandidates = params.SolidCandidateCount + params.CutoutCandidateCount;
        $if((dirtyTotal != 0u) & (localIdx < batch.ClusterCount) & (globalIdx < totalCandidates)) {
            $bool isCutout = globalIdx >= params.SolidCandidateCount;
            $uint countIdx = select(0u, 1u, isCutout);
            $uint baseOff = select(0u, batch.SolidDrawCap, isCutout);
            $uint cap = select(batch.SolidDrawCap, batch.CutoutDrawCap, isCutout);

            Var<TitanClusterInstanceData> cl = candidateClusters.read(localIdx);
            $uint4 entry = heap.buffer<uint4>(cl.PageSlot).read(cl.ClusterTexelOffset);
            $uint minQX = entry.x & 0xFFFFu;
            $uint minQY = entry.x >> 16u;
            $uint minQZ = entry.y & 0xFFFFu;
            $uint maxQX = entry.y >> 16u;
            $uint maxQY = entry.z & 0xFFFFu;
            $uint maxQZ = entry.z >> 16u;
            $uint quadCount = ((entry.w >> 20u) & 0x3Fu) + 1u;

            $float3 minLocal = make_float3(cast<float>(minQX), cast<float>(minQY), cast<float>(minQZ)) * (1.f / 2048.f) - 8.f - kClusterQuantPad;
            $float3 maxLocal = make_float3(cast<float>(maxQX), cast<float>(maxQY), cast<float>(maxQZ)) * (1.f / 2048.f) - 8.f + kClusterQuantPad;
            $float3 relOrigin = make_float3(
                cast<float>(cl.Origin[0] - params.AnchorBlock[0]),
                cast<float>(cl.Origin[1] - params.AnchorBlock[1]),
                cast<float>(cl.Origin[2] - params.AnchorBlock[2]));
            $float3 right = make_float3(params.LightRight[0], params.LightRight[1], params.LightRight[2]);
            $float3 up = make_float3(params.LightUp[0], params.LightUp[1], params.LightUp[2]);
            $float3 fwd = make_float3(params.LightForward[0], params.LightForward[1], params.LightForward[2]);
            $float3 lMin = make_float3(0.f);
            $float3 lMax = make_float3(0.f);
            ProjectAabbToLightSpace(relOrigin + minLocal, relOrigin + maxLocal, right, up, fwd, lMin, lMax);

            $uint extFlag = (cl.Flags >> 17u) & 1u;
            $uint cutoutFlag = select(0u, 1u, isCutout);

            for (uint32_t c = 0u; c < kTitanVsmMaxCascades; ++c) {
                $if(c < params.CascadeCount) {
                    $int originX = params.CascadeOriginSnap[c * 4u + 0u];
                    $int originY = params.CascadeOriginSnap[c * 4u + 1u];
                    $float invPageSize = params.CascadeBounds[c * 4u + 1u];
                    $float zOrigin = params.CascadeBounds[c * 4u + 3u];
                    $if((lMax.z >= zOrigin - params.ZHalfExtent) & (lMin.z <= zOrigin + params.ZHalfExtent)) {
                        $int gxMin = luisa::compute::max(SafePageFloor(lMin.x * invPageSize, originX), originX);
                        $int gxMax = luisa::compute::min(SafePageFloor(lMax.x * invPageSize, originX), originX + 15);
                        $int gyMin = luisa::compute::max(SafePageFloor(lMin.y * invPageSize, originY), originY);
                        $int gyMax = luisa::compute::min(SafePageFloor(lMax.y * invPageSize, originY), originY + 15);
                        $if((gxMin <= gxMax) & (gyMin <= gyMax)) {
                            $uint spanX = cast<uint32_t>(gxMax - gxMin + 1);
                            $uint spanY = cast<uint32_t>(gyMax - gyMin + 1);
                            for (const auto& dy : dynamic_range(spanY)) {
                                $int wy = gyMin + cast<int32_t>(dy);
                                $uint ty = as<uint32_t>(wy) & 15u;
                                for (const auto& dx : dynamic_range(spanX)) {
                                    $int wx = gxMin + cast<int32_t>(dx);
                                    $uint tx = as<uint32_t>(wx) & 15u;
                                    $uint vPage = c * kTitanVsmPagesPerCascade + ty * kTitanVsmGridDim + tx;
                                    $uint dirtyWord = dirtyPageBitset.read(vPage >> 5u);
                                    $if((dirtyWord & (1u << (vPage & 31u))) != 0u) {
                                        $uint ptEntry = pageTable.atomic(vPage).fetch_or(0u);
                                        $if((ptEntry & kTitanVsmPageHasStatic) != 0u) {
                                            $if(isCutout & ((ptEntry & kTitanVsmPageHasCutout) == 0u)) {
                                                pageTable.atomic(vPage).fetch_or(kTitanVsmPageHasCutout);
                                            };
                                            $uint slot = outCounts.atomic(countIdx).fetch_add(1u);
                                            $if(slot < cap) {
                                                $uint dstSlot = baseOff + slot;
                                                $uint phys = (ptEntry >> kTitanVsmPageStaticShift) & kTitanVsmPageStaticMask;
                                                Var<TitanVsmDrawInstance> inst;
                                                inst.Origin[0] = cl.Origin[0];
                                                inst.Origin[1] = cl.Origin[1];
                                                inst.Origin[2] = cl.Origin[2];
                                                inst.HotTexelOffset = cl.HotTexelOffset;
                                                inst.DictTexelOffset = cl.DictTexelOffset;
                                                inst.PageSlot = cl.PageSlot;
                                                inst.PackedPage = (c & 3u) | (phys << 2u) | (cutoutFlag << 12u) | (extFlag << 13u);
                                                inst.QuadCount = quadCount;
                                                inst.WorldPageX = wx;
                                                inst.WorldPageY = wy;
                                                inst.Pad[0] = 0u;
                                                inst.Pad[1] = 0u;
                                                outDraws.write(dstSlot, inst);
                                                $uint argBase = dstSlot * 5u;
                                                outIndirectWords.write(argBase + 0u, quadCount * 6u);
                                                outIndirectWords.write(argBase + 1u, 1u);
                                                outIndirectWords.write(argBase + 2u, 0u);
                                                outIndirectWords.write(argBase + 3u, 0u);
                                                outIndirectWords.write(argBase + 4u, dstSlot);
                                            }
                                            $else {
                                                // Defense-in-depth: never leave an overflowed page marked ResidentClean.
                                                pageTable.atomic(vPage).fetch_and(~kTitanVsmPageResidentClean);
                                                pageTable.atomic(vPage).fetch_or(kTitanVsmPageDirty);
                                            };
                                        };
                                    };
                                }
                            }
                        };
                    };
                };
            }
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanVsmCull360Signature>(target, kernel, out, error);
}

bool CompileTitanVsmStaticSolid(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    RasterStageKernel<VsmDepthVarying(VsmStaticSolidVertexIn, TitanVsmParams, BindlessArray)> vs =
        [d3d = target.D3D12](const Var<VsmStaticSolidVertexIn>& in,
                             const Var<TitanVsmParams>& params,
                             BindlessVar heap) {
            $uint quadInCluster = in.VertexId >> 2u;
            $uint corner = in.VertexId & 3u;
            $uint4 hotWord = heap.buffer<uint4>(in.Packed.z).read(in.Packed.x + quadInCluster * 2u + (corner >> 1u));
            $uint2 cornerWord = select(hotWord.zw(), hotWord.xy(), (corner & 1u) == 0u);
            $float3 localPos = UnpackTitanLocalPos(cornerWord);
            $float3 p = make_float3(
                localPos.x + cast<float>(in.Origin.x - params.AnchorBlock[0]),
                localPos.y + cast<float>(in.Origin.y - params.AnchorBlock[1]),
                localPos.z + cast<float>(in.Origin.z - params.AnchorBlock[2]));

            $uint c = in.Packed.w & 3u;
            $uint phys = (in.Packed.w >> 2u) & kTitanVsmPageStaticMask;
            $float pageSize = 2.f;
            $float invPageSize = 0.5f;
            $float radius = 16.f;
            $float zOrigin = 0.f;
            ReadCascadeBounds(params, c, pageSize, invPageSize, radius, zOrigin);

            $float3 right = make_float3(params.LightRight[0], params.LightRight[1], params.LightRight[2]);
            $float3 up = make_float3(params.LightUp[0], params.LightUp[1], params.LightUp[2]);
            $float3 fwd = make_float3(params.LightForward[0], params.LightForward[1], params.LightForward[2]);
            $float2 tileLocalUv = make_float2(
                (dot(p, right) - cast<float>(in.WorldPage.x) * pageSize) * invPageSize,
                (dot(p, up) - cast<float>(in.WorldPage.y) * pageSize) * invPageSize);
            $uint px = phys & (params.StaticPagesPerAxis - 1u);
            $uint py = phys / params.StaticPagesPerAxis;
            $float invTiles = 1.f / cast<float>(params.StaticPagesPerAxis);
            $float atlasU = (cast<float>(px) + tileLocalUv.x) * invTiles;
            $float atlasV = (cast<float>(py) + tileLocalUv.y) * invTiles;
            $float ndcZ = 0.5f - (dot(p, fwd) - zOrigin) * params.InvZSpan;
            $float4 clip = make_float4(atlasU * 2.f - 1.f, atlasV * 2.f - 1.f, ndcZ, 1.f);
            if (d3d) clip.y = -clip.y;

            Var<VsmDepthVarying> outV;
            outV.Position = clip;
            outV.TileLocalUv = tileLocalUv;
            return outV;
        };
    RasterStageKernel<void(VsmDepthVarying)> ps = [](const Var<VsmDepthVarying>& in) {
        $if((in.TileLocalUv.x < 0.f) | (in.TileLocalUv.x >= 1.f) |
            (in.TileLocalUv.y < 0.f) | (in.TileLocalUv.y >= 1.f)) {
            raster_discard();
        };
    };
    return compiler::CompileLuisaRasterKernel<TitanVsmStaticSolidSignature>(target, vs, ps, out, error);
}

bool CompileTitanVsmStaticCutout(const compiler::LuisaTargetConfig& target, uint32_t filterMode, compiler::LuisaCompiledArtifact& out, std::string& error) {
    const SamplerFilter filter = ResolveAtlasFilter(filterMode, target.SamplerAnisotropy);
    RasterStageKernel<VsmCutoutVarying(VsmStaticSolidVertexIn, TitanVsmParams, BindlessArray)> vs =
        [d3d = target.D3D12](const Var<VsmStaticSolidVertexIn>& in,
                             const Var<TitanVsmParams>& params,
                             BindlessVar heap) {
            $uint quadInCluster = in.VertexId >> 2u;
            $uint corner = in.VertexId & 3u;
            $uint hotBase = in.Packed.x + quadInCluster * 2u;
            $uint4 h0 = heap.buffer<uint4>(in.Packed.z).read(hotBase);
            $uint4 h1 = heap.buffer<uint4>(in.Packed.z).read(hotBase + 1u);
            $uint2 cornerWord = select(
                select(h1.zw(), h1.xy(), corner == 2u),
                select(h0.zw(), h0.xy(), corner == 0u),
                corner < 2u);
            $uint dictIdx = (h0.y >> 16u) | (h0.w & 0xFFFF0000u);
            $float baseA = UnpackByteF((h1.y >> 16u) | (h1.w & 0xFFFF0000u), 3u);
            $uint dictBase = in.Packed.y + dictIdx * 3u;
            $uint4 uvWord = heap.buffer<uint4>(in.Packed.z).read(dictBase + (corner >> 1u));
            $uint2 uvBits = select(uvWord.zw(), uvWord.xy(), (corner & 1u) == 0u);
            $uint4 tintWord = heap.buffer<uint4>(in.Packed.z).read(dictBase + 2u);
            $uint packedTint = select(
                select(tintWord.w, tintWord.z, corner == 2u),
                select(tintWord.y, tintWord.x, corner == 0u),
                corner < 2u);
            $float tintA = UnpackByteF(packedTint, 3u);

            $float3 localPos = UnpackTitanLocalPos(cornerWord);
            $float3 p = make_float3(
                localPos.x + cast<float>(in.Origin.x - params.AnchorBlock[0]),
                localPos.y + cast<float>(in.Origin.y - params.AnchorBlock[1]),
                localPos.z + cast<float>(in.Origin.z - params.AnchorBlock[2]));

            $uint c = in.Packed.w & 3u;
            $uint phys = (in.Packed.w >> 2u) & kTitanVsmPageStaticMask;
            $uint extendedColor = (in.Packed.w >> 13u) & 1u;
            $float pageSize = 2.f;
            $float invPageSize = 0.5f;
            $float radius = 16.f;
            $float zOrigin = 0.f;
            ReadCascadeBounds(params, c, pageSize, invPageSize, radius, zOrigin);

            $float3 right = make_float3(params.LightRight[0], params.LightRight[1], params.LightRight[2]);
            $float3 up = make_float3(params.LightUp[0], params.LightUp[1], params.LightUp[2]);
            $float3 fwd = make_float3(params.LightForward[0], params.LightForward[1], params.LightForward[2]);
            $float2 tileLocalUv = make_float2(
                (dot(p, right) - cast<float>(in.WorldPage.x) * pageSize) * invPageSize,
                (dot(p, up) - cast<float>(in.WorldPage.y) * pageSize) * invPageSize);
            $uint px = phys & (params.StaticPagesPerAxis - 1u);
            $uint py = phys / params.StaticPagesPerAxis;
            $float invTiles = 1.f / cast<float>(params.StaticPagesPerAxis);
            $float atlasU = (cast<float>(px) + tileLocalUv.x) * invTiles;
            $float atlasV = (cast<float>(py) + tileLocalUv.y) * invTiles;
            $float ndcZ = 0.5f - (dot(p, fwd) - zOrigin) * params.InvZSpan;
            $float4 clip = make_float4(atlasU * 2.f - 1.f, atlasV * 2.f - 1.f, ndcZ, 1.f);
            if (d3d) clip.y = -clip.y;

            Var<VsmCutoutVarying> outV;
            outV.Position = clip;
            outV.TileLocalUv = tileLocalUv;
            outV.Uv = make_float2(as<float>(uvBits.x), as<float>(uvBits.y));
            outV.Alpha = select(1.f, baseA * tintA, extendedColor != 0u);
            return outV;
        };
    RasterStageKernel<void(VsmCutoutVarying, TitanVisCutoutPixelParams, Image<float>)> ps =
        [filter](const Var<VsmCutoutVarying>& in, const Var<TitanVisCutoutPixelParams>& params, ImageVar<float> atlas) {
            $if((in.TileLocalUv.x < 0.f) | (in.TileLocalUv.x >= 1.f) |
                (in.TileLocalUv.y < 0.f) | (in.TileLocalUv.y >= 1.f)) {
                raster_discard();
            };
            $float2 dx = ddx(in.Uv);
            $float2 dy = ddy(in.Uv);
            $float2 pixel = make_float2(params.PixelSize[0], params.PixelSize[1]);
            $float alpha = SampleTerrainAtlasRgss(atlas, in.Uv, dx, dy, pixel, 0u, filter).w * in.Alpha;
            $if(alpha < params.Cutoff) {
                raster_discard();
            };
        };
    return compiler::CompileLuisaRasterKernel<TitanVsmStaticCutoutSignature>(target, vs, ps, out, error);
}

bool CompileTitanVsmCullDynamic(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel1D kernel = [](const Var<TitanVsmParams>& params,
                         const Var<TitanVsmDynamicBatchParams>& batch,
                         ByteBufferVar instances,
                         BufferVar<uint32_t> activeDynamicPages,
                         BufferVar<uint32_t> vsmStats,
                         BufferVar<TitanVsmUint4> dynPairs,
                         BufferVar<uint32_t> dynIndirectArgs) {
        set_block_size(64u);
        $uint dynTotal = luisa::compute::min(vsmStats.read(3u), kTitanVsmMaxDynamicPages);
        $uint instIdx = dispatch_id().x;
        $if((dynTotal != 0u) & (instIdx < batch.InstanceCount)) {
            $uint base = instIdx * 192u;
            $float3 rawMin = make_float3(instances.read<float>(base + 152u),
                                         instances.read<float>(base + 156u),
                                         instances.read<float>(base + 160u));
            $float3 rawMax = make_float3(instances.read<float>(base + 164u),
                                         instances.read<float>(base + 168u),
                                         instances.read<float>(base + 172u));
            $bool validBox = (rawMax.x >= rawMin.x) & (rawMax.y >= rawMin.y) & (rawMax.z >= rawMin.z);
            $if(validBox) {
                $float3 camRel = make_float3(params.CameraRel[0], params.CameraRel[1], params.CameraRel[2]);
                $float3 right = make_float3(params.LightRight[0], params.LightRight[1], params.LightRight[2]);
                $float3 up = make_float3(params.LightUp[0], params.LightUp[1], params.LightUp[2]);
                $float3 fwd = make_float3(params.LightForward[0], params.LightForward[1], params.LightForward[2]);
                $float3 lMin = make_float3(0.f);
                $float3 lMax = make_float3(0.f);
                ProjectAabbToLightSpace(rawMin + camRel, rawMax + camRel, right, up, fwd, lMin, lMax);

                for (const auto& dynSlot : dynamic_range(dynTotal)) {
                    $uint vPage = activeDynamicPages.read(dynSlot);
                    $uint c = vPage >> 8u;
                    $uint local = vPage & 255u;
                    $uint tx = local & 15u;
                    $uint ty = local >> 4u;
                    $int originX = 0;
                    $int originY = 0;
                    $int zSnap = 0;
                    ReadCascadeOriginAndSnap(params, c, originX, originY, zSnap);
                    $float pageSize = 2.f;
                    $float invPageSize = 0.5f;
                    $float radius = 16.f;
                    $float zOrigin = 0.f;
                    ReadCascadeBounds(params, c, pageSize, invPageSize, radius, zOrigin);
                    $int wx = 0;
                    $int wy = 0;
                    ToroidalWorldPage(originX, originY, tx, ty, wx, wy);
                    $float pMinX = cast<float>(wx) * pageSize;
                    $float pMaxX = pMinX + pageSize;
                    $float pMinY = cast<float>(wy) * pageSize;
                    $float pMaxY = pMinY + pageSize;
                    $float pMinZ = zOrigin - params.ZHalfExtent;
                    $float pMaxZ = zOrigin + params.ZHalfExtent;
                    $bool ov = (lMax.x >= pMinX) & (lMin.x <= pMaxX) &
                               (lMax.y >= pMinY) & (lMin.y <= pMaxY) &
                               (lMax.z >= pMinZ) & (lMin.z <= pMaxZ);
                    $if(ov) {
                        $uint slot = dynIndirectArgs.atomic(1u).fetch_add(1u);
                        $if(slot < batch.MaxDynPairs) {
                            Var<TitanVsmUint4> pair;
                            pair.X = instIdx;
                            pair.Y = dynSlot | (c << 16u);
                            pair.Z = as<uint32_t>(wx);
                            pair.W = as<uint32_t>(wy);
                            dynPairs.write(slot, pair);
                        };
                    };
                }
            };
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanVsmCullDynamicSignature>(target, kernel, out, error);
}

bool CompileTitanVsmDynamicSolid(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    RasterStageKernel<VsmDepthVarying(VsmRigidSolidVertexIn, TitanVsmParams, TitanVsmDynamicBatchParams, ByteBuffer, Buffer<TitanVsmUint4>)> vs =
        [d3d = target.D3D12](const Var<VsmRigidSolidVertexIn>& in,
                             const Var<TitanVsmParams>& params,
                             const Var<TitanVsmDynamicBatchParams>& batch,
                             ByteBufferVar instances,
                             BufferVar<TitanVsmUint4> dynPairs) {
            Var<VsmDepthVarying> outV;
            outV.Position = make_float4(2.f, 2.f, 0.f, 1.f);
            outV.TileLocalUv = make_float2(-1.f, -1.f);
            $if(in.InstanceId < batch.MaxDynPairs) {
                Var<TitanVsmUint4> pair = dynPairs.read(in.InstanceId);
                $uint base = pair.X * 192u;
                $float4 c0 = instances.read<float4>(base + 24u);
                $float4 c1 = instances.read<float4>(base + 40u);
                $float4 c2 = instances.read<float4>(base + 56u);
                $float4 c3 = instances.read<float4>(base + 72u);
                $float4x4 worldRel = make_float4x4(c0, c1, c2, c3);
                $float3 camRel = make_float3(params.CameraRel[0], params.CameraRel[1], params.CameraRel[2]);
                $float3 p = (worldRel * make_float4(in.LocalPos, 1.f)).xyz() + camRel;

                $uint dynSlot = pair.Y & 0xFFFFu;
                $uint c = (pair.Y >> 16u) & 3u;
                $int wx = as<int32_t>(pair.Z);
                $int wy = as<int32_t>(pair.W);
                $float pageSize = 2.f;
                $float invPageSize = 0.5f;
                $float radius = 16.f;
                $float zOrigin = 0.f;
                ReadCascadeBounds(params, c, pageSize, invPageSize, radius, zOrigin);

                $float3 right = make_float3(params.LightRight[0], params.LightRight[1], params.LightRight[2]);
                $float3 up = make_float3(params.LightUp[0], params.LightUp[1], params.LightUp[2]);
                $float3 fwd = make_float3(params.LightForward[0], params.LightForward[1], params.LightForward[2]);
                $float2 tileLocalUv = make_float2(
                    (dot(p, right) - cast<float>(wx) * pageSize) * invPageSize,
                    (dot(p, up) - cast<float>(wy) * pageSize) * invPageSize);
                $uint dpx = dynSlot & (params.DynamicPagesPerAxis - 1u);
                $uint dpy = dynSlot / params.DynamicPagesPerAxis;
                $float invTiles = 1.f / cast<float>(params.DynamicPagesPerAxis);
                $float atlasU = (cast<float>(dpx) + tileLocalUv.x) * invTiles;
                $float atlasV = (cast<float>(dpy) + tileLocalUv.y) * invTiles;
                $float ndcZ = 0.5f - (dot(p, fwd) - zOrigin) * params.InvZSpan;
                $float4 clip = make_float4(atlasU * 2.f - 1.f, atlasV * 2.f - 1.f, ndcZ, 1.f);
                if (d3d) clip.y = -clip.y;
                outV.Position = clip;
                outV.TileLocalUv = tileLocalUv;
            };
            return outV;
        };
    RasterStageKernel<void(VsmDepthVarying)> ps = [](const Var<VsmDepthVarying>& in) {
        $if((in.TileLocalUv.x < 0.f) | (in.TileLocalUv.x >= 1.f) |
            (in.TileLocalUv.y < 0.f) | (in.TileLocalUv.y >= 1.f)) {
            raster_discard();
        };
    };
    return compiler::CompileLuisaRasterKernel<TitanVsmDynamicSolidSignature>(target, vs, ps, out, error);
}

bool CompileTitanVsmDynamicCutout(const compiler::LuisaTargetConfig& target, bool linear, compiler::LuisaCompiledArtifact& out, std::string& error) {
    const SamplerFilter albedoFilter = linear ? SamplerFilter::LINEAR_POINT : SamplerFilter::POINT;
    RasterStageKernel<VsmCutoutVarying(VsmRigidVertexIn, TitanVsmParams, TitanVsmDynamicBatchParams, ByteBuffer, Buffer<TitanVsmUint4>)> vs =
        [d3d = target.D3D12](const Var<VsmRigidVertexIn>& in,
                             const Var<TitanVsmParams>& params,
                             const Var<TitanVsmDynamicBatchParams>& batch,
                             ByteBufferVar instances,
                             BufferVar<TitanVsmUint4> dynPairs) {
            Var<VsmCutoutVarying> outV;
            outV.Position = make_float4(2.f, 2.f, 0.f, 1.f);
            outV.TileLocalUv = make_float2(-1.f, -1.f);
            outV.Uv = make_float2(0.f);
            outV.Alpha = 0.f;
            $if(in.InstanceId < batch.MaxDynPairs) {
                Var<TitanVsmUint4> pair = dynPairs.read(in.InstanceId);
                $uint base = pair.X * 192u;
                $uint colorWord = instances.read<uint32_t>(base + 8u);
                $float4 c0 = instances.read<float4>(base + 24u);
                $float4 c1 = instances.read<float4>(base + 40u);
                $float4 c2 = instances.read<float4>(base + 56u);
                $float4 c3 = instances.read<float4>(base + 72u);
                $float4 uvRect = instances.read<float4>(base + 176u);
                $float4x4 worldRel = make_float4x4(c0, c1, c2, c3);
                $float3 camRel = make_float3(params.CameraRel[0], params.CameraRel[1], params.CameraRel[2]);
                $float3 p = (worldRel * make_float4(in.LocalPos, 1.f)).xyz() + camRel;

                $uint dynSlot = pair.Y & 0xFFFFu;
                $uint c = (pair.Y >> 16u) & 3u;
                $int wx = as<int32_t>(pair.Z);
                $int wy = as<int32_t>(pair.W);
                $float pageSize = 2.f;
                $float invPageSize = 0.5f;
                $float radius = 16.f;
                $float zOrigin = 0.f;
                ReadCascadeBounds(params, c, pageSize, invPageSize, radius, zOrigin);

                $float3 right = make_float3(params.LightRight[0], params.LightRight[1], params.LightRight[2]);
                $float3 up = make_float3(params.LightUp[0], params.LightUp[1], params.LightUp[2]);
                $float3 fwd = make_float3(params.LightForward[0], params.LightForward[1], params.LightForward[2]);
                $float2 tileLocalUv = make_float2(
                    (dot(p, right) - cast<float>(wx) * pageSize) * invPageSize,
                    (dot(p, up) - cast<float>(wy) * pageSize) * invPageSize);
                $uint dpx = dynSlot & (params.DynamicPagesPerAxis - 1u);
                $uint dpy = dynSlot / params.DynamicPagesPerAxis;
                $float invTiles = 1.f / cast<float>(params.DynamicPagesPerAxis);
                $float atlasU = (cast<float>(dpx) + tileLocalUv.x) * invTiles;
                $float atlasV = (cast<float>(dpy) + tileLocalUv.y) * invTiles;
                $float ndcZ = 0.5f - (dot(p, fwd) - zOrigin) * params.InvZSpan;
                $float4 clip = make_float4(atlasU * 2.f - 1.f, atlasV * 2.f - 1.f, ndcZ, 1.f);
                if (d3d) clip.y = -clip.y;
                outV.Position = clip;
                outV.TileLocalUv = tileLocalUv;
                outV.Uv = make_float2(lerp(uvRect.x, uvRect.y, in.LocalUv.x),
                                      lerp(uvRect.z, uvRect.w, in.LocalUv.y));
                outV.Alpha = UnpackByteF(colorWord, 3u);
            };
            return outV;
        };
    RasterStageKernel<void(VsmCutoutVarying, TitanVsmDynamicBatchParams, Image<float>)> ps =
        [albedoFilter](const Var<VsmCutoutVarying>& in,
                       const Var<TitanVsmDynamicBatchParams>& batch,
                       ImageVar<float> albedoTex) {
            $if((in.TileLocalUv.x < 0.f) | (in.TileLocalUv.x >= 1.f) |
                (in.TileLocalUv.y < 0.f) | (in.TileLocalUv.y >= 1.f)) {
                raster_discard();
            };
            $float thresh = select(batch.AlphaCutoff, 0.1f, batch.AlphaCutoff <= 0.f);
            $float alpha = albedoTex.sample(in.Uv, albedoFilter, SamplerAddress::EDGE).w * in.Alpha;
            $if(alpha < thresh) {
                raster_discard();
            };
        };
    return compiler::CompileLuisaRasterKernel<TitanVsmDynamicCutoutSignature>(target, vs, ps, out, error);
}

bool CompileTitanVsmClampUint(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel1D kernel = [](const Var<TitanVsmClampParams>& params,
                         BufferVar<uint32_t> targetBuf) {
        set_block_size(32u);
        $if(dispatch_id().x == 0u) {
            $if(params.Cap0 == 0u) {
                targetBuf.write(params.Index0, 0u);
            }
            $else {
                $uint v0 = targetBuf.read(params.Index0);
                targetBuf.write(params.Index0, luisa::compute::min(v0, params.Cap0));
            };
            $if(params.Index1 != params.Index0) {
                $if(params.Cap1 == 0u) {
                    targetBuf.write(params.Index1, 0u);
                }
                $else {
                    $uint v1 = targetBuf.read(params.Index1);
                    targetBuf.write(params.Index1, luisa::compute::min(v1, params.Cap1));
                };
            };
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanVsmClampUintSignature>(target, kernel, out, error);
}

bool CompileTitanVsmZeroIndirect(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel1D kernel = [](const Var<TitanVsmZeroIndirectParams>& zp,
                         BufferVar<uint32_t> vsmStats,
                         BufferVar<uint32_t> outCounts,
                         BufferVar<uint32_t> outIndirectWords) {
        set_block_size(64u);
        $uint idx = dispatch_id().x;
        $uint totalCap = zp.SolidDrawCap + zp.CutoutDrawCap;
        $bool active = (zp.Unconditional != 0u) | (vsmStats.read(2u) != 0u);
        $if(active & (idx < totalCap)) {
            $bool shouldZero = zp.Unconditional != 0u;
            $if(!shouldZero) {
                $if(idx < zp.SolidDrawCap) {
                    shouldZero = idx >= outCounts.read(0u);
                }
                $else {
                    shouldZero = (idx - zp.SolidDrawCap) >= outCounts.read(1u);
                };
            };
            $if(shouldZero) {
                $uint argBase = idx * 5u;
                outIndirectWords.write(argBase + 0u, 0u);
                outIndirectWords.write(argBase + 1u, 0u);
                outIndirectWords.write(argBase + 2u, 0u);
                outIndirectWords.write(argBase + 3u, 0u);
                outIndirectWords.write(argBase + 4u, 0u);
            };
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanVsmZeroIndirectSignature>(target, kernel, out, error);
}

bool CompileTitanVsmProbe(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel1D kernel = [](const Var<TitanVsmParams>& params,
                         const Var<TitanVsmProbeParams>& probe,
                         BufferVar<TitanVsmProbePoint> points,
                         BufferVar<uint32_t> pageTable,
                         ImageVar<float> staticAtlas,
                         ImageVar<float> dynamicAtlas,
                         BufferVar<float> outVis) {
        set_block_size(64u);
        $uint idx = dispatch_id().x;
        $if(idx < probe.PointCount) {
            Var<TitanVsmProbePoint> pt = points.read(idx);
            $float vis = SampleVsmShadowHard(params, make_float3(pt.X, pt.Y, pt.Z), probe.Bias,
                                             pageTable, staticAtlas, dynamicAtlas);
            outVis.write(idx, vis);
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanVsmProbeSignature>(target, kernel, out, error);
}

Float3 DecodeOct8Packed(const UInt& packed) {
    $float ox = (cast<float>(packed & 255u) / 255.f) * 2.f - 1.f;
    $float oy = (cast<float>((packed >> 8u) & 255u) / 255.f) * 2.f - 1.f;
    $float3 v = make_float3(ox, oy, 1.f - abs(ox) - abs(oy));
    $float t = luisa::compute::max(-v.z, 0.f);
    return normalize(make_float3(
        v.x + select(t, -t, v.x >= 0.f),
        v.y + select(t, -t, v.y >= 0.f),
        v.z));
}

Float InterleavedGradientNoise(const UInt2& px) {
    $float2 p = make_float2(px);
    return fract(52.9829189f * fract(dot(p, make_float2(0.06711056f, 0.00583715f))));
}

Float2 VogelDiskSample(uint32_t sampleIdx, uint32_t sampleCount, const Float& phi) {
    const float r = std::sqrt((static_cast<float>(sampleIdx) + 0.5f) / static_cast<float>(sampleCount));
    $float theta = static_cast<float>(sampleIdx) * kGoldenAngle + phi;
    return make_float2(cos(theta), sin(theta)) * r;
}

// Samples max(staticDepth, dynamicDepth) at arbitrary light-space (lx, ly) inside cascade c.
// Resolves each tap's virtual page independently so penumbras crossing 128x128 page boundaries stay seamless.
// Returns >= 0.0f (0.0f = empty sky depth), or -1.0f if outside cascade c or unmapped.
Float SampleVsmDepthAtLightXY(const Var<TitanVsmParams>& params,
                              const UInt& c,
                              const Int& originX,
                              const Int& originY,
                              const Float& pageSize,
                              const Float& invPageSize,
                              const Float& lx,
                              const Float& ly,
                              const BufferVar<uint32_t>& pageTable,
                              const ImageVar<float>& staticAtlas,
                              const ImageVar<float>& dynamicAtlas) {
    $int wx = SafePageFloor(lx * invPageSize, originX);
    $int wy = SafePageFloor(ly * invPageSize, originY);
    $float outDepth = -1.f;
    $bool inside = (wx >= originX) & (wx < originX + 16) &
                   (wy >= originY) & (wy < originY + 16);
    $if(inside) {
        $uint tx = as<uint32_t>(wx) & 15u;
        $uint ty = as<uint32_t>(wy) & 15u;
        $uint vPage = c * kTitanVsmPagesPerCascade + ty * kTitanVsmGridDim + tx;
        $uint entry = pageTable.read(vPage);
        $if((entry & kTitanVsmPageResidentClean) != 0u) {
            $float tileU = (lx - cast<float>(wx) * pageSize) * invPageSize;
            $float tileV = (ly - cast<float>(wy) * pageSize) * invPageSize;
            $uint texX = clamp(cast<uint32_t>(floor(tileU * float(kTitanVsmPageTexels))), 0u, kTitanVsmPageTexels - 1u);
            $uint texY = clamp(cast<uint32_t>(floor(tileV * float(kTitanVsmPageTexels))), 0u, kTitanVsmPageTexels - 1u);
            $uint phys = (entry >> kTitanVsmPageStaticShift) & kTitanVsmPageStaticMask;
            $uint px = phys & (params.StaticPagesPerAxis - 1u);
            $uint py = phys / params.StaticPagesPerAxis;
            $float staticZ = staticAtlas.read(make_uint2(px * kTitanVsmPageTexels + texX,
                                                         py * kTitanVsmPageTexels + texY))
                                 .x;
            $float dynZ = 0.f;
            $uint dynPlusOne = (entry >> kTitanVsmPageDynamicShift) & kTitanVsmPageDynamicMask;
            $if(dynPlusOne != 0u) {
                $uint dynSlot = dynPlusOne - 1u;
                $uint dpx = dynSlot & (kTitanVsmDynAtlasPagesX - 1u);
                $uint dpy = dynSlot / kTitanVsmDynAtlasPagesX;
                dynZ = dynamicAtlas.read(make_uint2(dpx * kTitanVsmPageTexels + texX,
                                                    dpy * kTitanVsmPageTexels + texY))
                           .x;
            };
            outDepth = luisa::compute::max(staticZ, dynZ);
        };
    };
    return outDepth;
}

// Evaluates physical 0.53 deg PCSS (or 4-tap fixed-radius hard PCF when enablePcss == 0) inside a single cascade.
// Returns visibility in [0, 1], or -1.0f if the center page itself is out of bounds or not resident.
Float EvaluateCascadePcss(const Var<TitanVsmParams>& params,
                          const UInt& c,
                          const Int& originX,
                          const Int& originY,
                          const Float& pageSize,
                          const Float& invPageSize,
                          const Float& zOrigin,
                          const Float3& anchorRelPos,
                          const Float3& nGeom,
                          const Float3& lightDir,
                          const Float& phi,
                          const UInt& enablePcss,
                          const BufferVar<uint32_t>& pageTable,
                          const ImageVar<float>& staticAtlas,
                          const ImageVar<float>& dynamicAtlas,
                          Float& outNormDist) {
    $float3 right = make_float3(params.LightRight[0], params.LightRight[1], params.LightRight[2]);
    $float3 up = make_float3(params.LightUp[0], params.LightUp[1], params.LightUp[2]);
    $float3 fwd = make_float3(params.LightForward[0], params.LightForward[1], params.LightForward[2]);

    $float texelSize = pageSize * (1.f / float(kTitanVsmPageTexels));
    $float rawNL = dot(nGeom, lightDir);
    $float cosNL = saturate(rawNL);
    $float sinNL = sqrt(saturate(1.f - cosNL * cosNL));
    $float3 pBiased = anchorRelPos +
                      nGeom * (texelSize * (0.75f + 1.35f * sinNL)) +
                      lightDir * (texelSize * 0.5f);
    $float lx = dot(pBiased, right);
    $float ly = dot(pBiased, up);
    $float lz = dot(pBiased, fwd);

    $float fx = lx * invPageSize;
    $float fy = ly * invPageSize;
    $float u = (fx - cast<float>(originX)) * (1.f / 16.f);
    $float v = (fy - cast<float>(originY)) * (1.f / 16.f);
    outNormDist = luisa::compute::max(abs(u - 0.5f), abs(v - 0.5f)) * 2.f;

    $float result = -1.f;
    $int wx = SafePageFloor(fx, originX);
    $int wy = SafePageFloor(fy, originY);
    $bool inside = (wx >= originX) & (wx < originX + 16) &
                   (wy >= originY) & (wy < originY + 16) &
                   (abs(lz - zOrigin) <= params.ZHalfExtent);
    $if(inside) {
        $uint tx = as<uint32_t>(wx) & 15u;
        $uint ty = as<uint32_t>(wy) & 15u;
        $uint vPage = c * kTitanVsmPagesPerCascade + ty * kTitanVsmGridDim + tx;
        $uint entry = pageTable.read(vPage);
        $if((entry & kTitanVsmPageResidentClean) != 0u) {
            $float receiverZ = 0.5f - (lz - zOrigin) * params.InvZSpan;
            $float depthBias = luisa::compute::max(1.5f * texelSize * params.InvZSpan, 2.5e-4f);

            // Analytical receiver-plane depth gradient keeps wide blocker/PCF disks free of
            // self-shadowing acne on 45 deg slopes and grazing sunrise/sunset planes (down to ~0.6 deg)
            // without inflating base depthBias.
            $float2 horizG = make_float2(0.f, 0.f);
            $float2 gradZ = make_float2(0.f, 0.f);
            $float diffInvCos = 0.f;
            $if(rawNL > 0.01f) {
                horizG = make_float2(dot(right, nGeom), dot(up, nGeom));
                constexpr float kInvCosClamp = 1.f / 0.15f;
                $float invCos = 1.f / luisa::compute::max(cosNL, 0.15f);
                gradZ = horizG * invCos;
                // Account for both the 0.15 slope clamp and worst-case PackOct8 normal tilt (~0.006 rad)
                // along the uphill direction only, so flat sunrise ground stays acne-free while real
                // vertical blockers still cast shadows and back-facing foliage stays unskipped.
                $float invCosFull = 1.f / luisa::compute::max(cosNL - kOct8NormalQuantMargin, 0.02f);
                diffInvCos = select(0.f, luisa::compute::max(invCosFull - kInvCosClamp, 0.f), cosNL < 0.15f);
            };

            auto evalTapPlaneAndBias = [&](const Float2& offset, Float& outPlaneZ, Float& outBias) {
                $float maxPlaneDeltaM = luisa::compute::min(6.75f * length(offset) + 2.f * texelSize, 24.f);
                $float dzM = clamp(dot(offset, gradZ), -maxPlaneDeltaM, maxPlaneDeltaM);
                outPlaneZ = clamp(receiverZ - dzM * params.InvZSpan, 0.f, 1.f);
                $float residualErrorM = luisa::compute::max(0.f, -dot(offset, horizG) * diffInvCos);
                outBias = depthBias + residualErrorM * params.InvZSpan;
            };

            $if(enablePcss == 0u) {
                // Hard-edge 4-tap PCF at fixed 1.0 texel radius for "pcss": false parity.
                $float pcfRadius = texelSize;
                $float litSum = 0.f;
                $uint validTaps = 0u;
                for (uint32_t i = 0u; i < 4u; ++i) {
                    $float2 offset = VogelDiskSample(i, 4u, phi) * pcfRadius;
                    $float dTap = SampleVsmDepthAtLightXY(
                        params, c, originX, originY, pageSize, invPageSize,
                        lx + offset.x, ly + offset.y, pageTable, staticAtlas, dynamicAtlas);
                    $if(dTap >= 0.f) {
                        $float tapPlaneZ = 0.f;
                        $float tapBias = 0.f;
                        evalTapPlaneAndBias(offset, tapPlaneZ, tapBias);
                        litSum += select(0.f, 1.f, (dTap <= 0.f) | (tapPlaneZ + tapBias >= dTap));
                        validTaps += 1u;
                    };
                }
                result = select(1.f, litSum / cast<float>(luisa::compute::max(validTaps, 1u)), validTaps != 0u);
            }
            $else {
                $float searchRadiusM = clamp(0.35f + 0.10f * cast<float>(c),
                                             2.f * texelSize,
                                             0.40f * pageSize);
                $float blockerDeltaSum = 0.f;
                $uint blockerCount = 0u;
                for (uint32_t i = 0u; i < 8u; ++i) {
                    $float2 offset = VogelDiskSample(i, 8u, phi) * searchRadiusM;
                    $float dTap = SampleVsmDepthAtLightXY(
                        params, c, originX, originY, pageSize, invPageSize,
                        lx + offset.x, ly + offset.y, pageTable, staticAtlas, dynamicAtlas);
                    $if(dTap > 0.f) {
                        $float tapPlaneZ = 0.f;
                        $float tapBias = 0.f;
                        evalTapPlaneAndBias(offset, tapPlaneZ, tapBias);
                        $if(dTap > tapPlaneZ + tapBias) {
                            blockerDeltaSum += (dTap - tapPlaneZ);
                            blockerCount += 1u;
                        };
                    };
                }
                // Full-lit early exit: skip 12-tap PCF when zero blockers were found.
                $if(blockerCount == 0u) {
                    result = 1.f;
                }
                $else {
                    $float avgDeltaZ = blockerDeltaSum / cast<float>(blockerCount);
                    $float blockerDistM = luisa::compute::max(0.f, avgDeltaZ * (2.f * params.ZHalfExtent));
                    $float penumbraRadiusM = clamp(blockerDistM * kSunAngularDiameterRatio,
                                                   0.65f * texelSize,
                                                   0.40f * pageSize);
                    $float pcfPhi = phi + 0.5f * kPi;
                    $float litSum = 0.f;
                    $uint validTaps = 0u;
                    for (uint32_t j = 0u; j < 12u; ++j) {
                        $float2 offset = VogelDiskSample(j, 12u, pcfPhi) * penumbraRadiusM;
                        $float dTap = SampleVsmDepthAtLightXY(
                            params, c, originX, originY, pageSize, invPageSize,
                            lx + offset.x, ly + offset.y, pageTable, staticAtlas, dynamicAtlas);
                        $if(dTap >= 0.f) {
                            $float tapPlaneZ = 0.f;
                            $float tapBias = 0.f;
                            evalTapPlaneAndBias(offset, tapPlaneZ, tapBias);
                            litSum += select(0.f, 1.f, (dTap <= 0.f) | (tapPlaneZ + tapBias >= dTap));
                            validTaps += 1u;
                        };
                    }
                    result = select(1.f, litSum / cast<float>(luisa::compute::max(validTaps, 1u)), validTaps != 0u);
                };
            };
        };
    };
    return result;
}

Float SampleVsmShadowPcss(const Var<TitanVsmParams>& params,
                          const Float3& anchorRelPos,
                          const Float3& nGeom,
                          const Float3& lightDir,
                          const Float& phi,
                          const UInt& enablePcss,
                          const BufferVar<uint32_t>& pageTable,
                          const ImageVar<float>& staticAtlas,
                          const ImageVar<float>& dynamicAtlas) {
    $float result = -1.f;
    $bool resolved = false;
    $bool wantBlend = false;
    $uint blendNext = 0u;
    $float blendFactor = 0.f;

    for (uint32_t c = 0u; c < kTitanVsmMaxCascades; ++c) {
        $if((!resolved) & (c < params.CascadeCount)) {
            $int originX = params.CascadeOriginSnap[c * 4u + 0u];
            $int originY = params.CascadeOriginSnap[c * 4u + 1u];
            $float pageSize = params.CascadeBounds[c * 4u + 0u];
            $float invPageSize = params.CascadeBounds[c * 4u + 1u];
            $float zOrigin = params.CascadeBounds[c * 4u + 3u];
            $float normDist = 0.f;
            $float visC = EvaluateCascadePcss(
                params, c, originX, originY, pageSize, invPageSize, zOrigin,
                anchorRelPos, nGeom, lightDir, phi, enablePcss,
                pageTable, staticAtlas, dynamicAtlas, normDist);
            $if(visC >= 0.f) {
                result = visC;
                resolved = true;
                $if((normDist > kCascadeBlendStart) & (c + 1u < params.CascadeCount)) {
                    wantBlend = true;
                    blendNext = c + 1u;
                    blendFactor = saturate((normDist - kCascadeBlendStart) * kCascadeBlendInvSpan);
                };
            };
        };
    }

    $if(wantBlend) {
        $int originX = 0;
        $int originY = 0;
        $int zSnap = 0;
        ReadCascadeOriginAndSnap(params, blendNext, originX, originY, zSnap);
        $float pageSize = 2.f;
        $float invPageSize = 0.5f;
        $float radius = 16.f;
        $float zOrigin = 0.f;
        ReadCascadeBounds(params, blendNext, pageSize, invPageSize, radius, zOrigin);
        $float nextNormDist = 0.f;
        $float visNext = EvaluateCascadePcss(
            params, blendNext, originX, originY, pageSize, invPageSize, zOrigin,
            anchorRelPos, nGeom, lightDir, phi, enablePcss,
            pageTable, staticAtlas, dynamicAtlas, nextNormDist);
        $if(visNext >= 0.f) {
            result = lerp(result, visNext, blendFactor);
        };
    };
    return result;
}

Float EvaluateContactShadows(const Float4x4& proj,
                             const Float4x4& invProj,
                             const Float3& viewPos,
                             const Float3& nGeomCam,
                             const Float3& lightDirCam,
                             const Float& jitter,
                             const UInt& screenWidth,
                             const UInt& screenHeight,
                             const ImageVar<float>& mainDepth) {
    constexpr uint32_t kSteps = 20u;
    constexpr float kMinDistM = 0.03f;
    constexpr float kMaxDistM = 0.55f;
    constexpr float kStepLenM = (kMaxDistM - kMinDistM) / static_cast<float>(kSteps);

    $float vis = 1.f;
    $if(dot(nGeomCam, lightDirCam) > 0.f) {
        $float startDist = length(viewPos);
        $float3 startPos = viewPos + nGeomCam * luisa::compute::max(0.015f, 0.0012f * startDist);
        $float2 screenF = make_float2(cast<float>(screenWidth), cast<float>(screenHeight));
        $float2 invScreen = 1.f / screenF;
        $int maxX = cast<int32_t>(screenWidth) - 1;
        $int maxY = cast<int32_t>(screenHeight) - 1;

        for (uint32_t i = 0u; i < kSteps; ++i) {
            $float stepDistM = kMinDistM + (static_cast<float>(i) + jitter) * kStepLenM;
            $float3 rayViewPos = startPos + lightDirCam * stepDistM;
            $float4 clip = proj * make_float4(rayViewPos, 1.f);
            $if((clip.w > 1e-5f) & (rayViewPos.z < -1e-5f)) {
                $float2 rayUv = (clip.xy() / clip.w) * 0.5f + 0.5f;
                $if((rayUv.x >= 0.f) & (rayUv.x < 1.f) & (rayUv.y >= 0.f) & (rayUv.y < 1.f)) {
                    $uint2 samplePx = make_uint2(
                        cast<uint32_t>(clamp(cast<int32_t>(floor(rayUv.x * screenF.x)), 0, maxX)),
                        cast<uint32_t>(clamp(cast<int32_t>(floor(rayUv.y * screenF.y)), 0, maxY)));
                    $float zScene = mainDepth.read(samplePx).x;
                    $if(zScene > 0.f) {
                        $float2 sampleUv = (make_float2(samplePx) + 0.5f) * invScreen;
                        $float2 sampleNdc = sampleUv * 2.f - 1.f;
                        $float4 sceneViewH = invProj * make_float4(sampleNdc.x, sampleNdc.y, zScene, 1.f);
                        $if(abs(sceneViewH.w) > 1e-6f) {
                            $float3 sceneViewPos = sceneViewH.xyz() / sceneViewH.w;
                            // Right-handed view space looks down -Z, so linear forward depth is -z.
                            $float dRay = -rayViewPos.z;
                            $float dScene = -sceneViewPos.z;
                            $float depthDiff = dRay - dScene;
                            $float thickness = 0.06f + 0.30f * stepDistM;
                            // Reject integer-pixel-snap self-intersections along the receiver's own plane at grazing angles.
                            $float heightAboveStart = dot(sceneViewPos - startPos, nGeomCam);
                            $if((depthDiff > 0.004f) & (depthDiff < thickness) & (heightAboveStart > 0.004f)) {
                                $float edge = luisa::compute::min(
                                    luisa::compute::min(rayUv.x, 1.f - rayUv.x),
                                    luisa::compute::min(rayUv.y, 1.f - rayUv.y));
                                $float edgeFade = saturate(edge * 20.f);
                                vis = luisa::compute::min(vis, 1.f - edgeFade);
                            };
                        };
                    };
                };
            };
        }
    };
    return vis;
}

bool CompileTitanHmapClear(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel2D kernel = [](const Var<TitanHmapParams>& params,
                         BufferVar<uint32_t> dirtyBitset,
                         BufferVar<uint32_t> accumHeights) {
        set_block_size(8u, 8u, 1u);
        $uint2 px = dispatch_id().xy();
        $if((px.x < kTitanHmapAtlasWidth) & (px.y < kTitanHmapAtlasHeight)) {
            $uint level = px.x >> 9u;
            $uint tx = px.x & (kTitanHmapGridDim - 1u);
            $uint ty = px.y;
            $uint bitIdx = level * kTitanHmapCellsPerLevel + ty * kTitanHmapGridDim + tx;
            $bool dirty = (params.FullRebuild != 0u) |
                          ((dirtyBitset.read(bitIdx >> 5u) & (1u << (bitIdx & 31u))) != 0u);
            $if(dirty) {
                $uint slotBase = bitIdx * 2u;
                accumHeights.write(slotBase + 0u, 0u);
                accumHeights.write(slotBase + 1u, 0u);
            };
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanHmapClearSignature>(target, kernel, out, error);
}

bool CompileTitanHmapSplat(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel1D kernel = [](const Var<TitanHmapParams>& params,
                         BindlessVar heap,
                         BufferVar<TitanClusterInstanceData> candidateClusters,
                         BufferVar<uint32_t> dirtyBitset,
                         BufferVar<uint32_t> accumHeights) {
        set_block_size(64u);
        $uint localIdx = dispatch_id().x;
        $uint globalIdx = params.BatchClusterOffset + localIdx;
        $uint totalCandidates = params.SolidCandidateCount + params.CutoutCandidateCount;
        $if((localIdx < params.BatchClusterCount) & (globalIdx < totalCandidates)) {
            $bool isCutout = globalIdx >= params.SolidCandidateCount;
            Var<TitanClusterInstanceData> cl = candidateClusters.read(localIdx);
            $int relOriginX = cl.Origin[0] - params.AnchorBlock[0];
            $int relOriginY = cl.Origin[1] - params.AnchorBlock[1];
            $int relOriginZ = cl.Origin[2] - params.AnchorBlock[2];
            $bool inRange = (abs(relOriginX) <= 65536) & (abs(relOriginY) <= 65536) & (abs(relOriginZ) <= 65536);
            $if(inRange) {
                $uint4 entry = heap.buffer<uint4>(cl.PageSlot).read(cl.ClusterTexelOffset);
                $uint minQX = entry.x & 0xFFFFu;
                $uint minQZ = entry.y & 0xFFFFu;
                $uint maxQX = entry.y >> 16u;
                $uint maxQY = entry.z & 0xFFFFu;
                $uint maxQZ = entry.z >> 16u;
                $uint bucket = (entry.w >> 26u) & 0x3Fu;

                $float maxLocalY = cast<float>(maxQY) * (1.f / 2048.f) - 8.f;
                // Quantize top elevation into strictly positive uint32_t; 0u is reserved for empty columns.
                $float relY = cast<float>(relOriginY) + maxLocalY;
                $float scaled = (relY + kTitanHmapHeightBias) * kTitanHmapHeightScale;
                $uint quantY = cast<uint32_t>(floor(clamp(scaled, 1.f, 1073741824.f) + 0.5f));

                auto splatLevel = [&](uint32_t level,
                                      const Int& anchorCellX,
                                      const Int& anchorCellZ,
                                      const Int& relOrigX,
                                      const Int& relOrigZ,
                                      const Int& rawMinX,
                                      const Int& rawMinZ,
                                      const Int& rawMaxX,
                                      const Int& rawMaxZ) {
                    $int gxMin = luisa::compute::max(rawMinX, relOrigX);
                    $int gxMax = luisa::compute::min(rawMaxX, relOrigX + static_cast<int32_t>(kTitanHmapGridDim - 1u));
                    $int gzMin = luisa::compute::max(rawMinZ, relOrigZ);
                    $int gzMax = luisa::compute::min(rawMaxZ, relOrigZ + static_cast<int32_t>(kTitanHmapGridDim - 1u));
                    $if((gxMin <= gxMax) & (gzMin <= gzMax)) {
                        $uint spanX = cast<uint32_t>(gxMax - gxMin + 1);
                        $uint spanZ = cast<uint32_t>(gzMax - gzMin + 1);
                        const uint32_t levelOffset = level * kTitanHmapCellsPerLevel;
                        for (const auto& dz : dynamic_range(spanZ)) {
                            $int cz = gzMin + cast<int32_t>(dz);
                            $uint ty = (as<uint32_t>(anchorCellZ) + as<uint32_t>(cz)) & (kTitanHmapGridDim - 1u);
                            $uint rowBase = levelOffset + ty * kTitanHmapGridDim;
                            for (const auto& dx : dynamic_range(spanX)) {
                                $int cx = gxMin + cast<int32_t>(dx);
                                $uint tx = (as<uint32_t>(anchorCellX) + as<uint32_t>(cx)) & (kTitanHmapGridDim - 1u);
                                $uint bitIdx = rowBase + tx;
                                $if((params.FullRebuild != 0u) |
                                    ((dirtyBitset.read(bitIdx >> 5u) & (1u << (bitIdx & 31u))) != 0u)) {
                                    $uint slotBase = bitIdx * 2u;
                                    $if(!isCutout) {
                                        accumHeights.atomic(slotBase + 0u).fetch_max(quantY);
                                    };
                                    accumHeights.atomic(slotBase + 1u).fetch_max(quantY);
                                };
                            }
                        }
                    };
                };

                // Exact 1/2048-block fixed-point bounds relative to even AnchorBlock[0, 2].
                // Every quad in buckets 0..5 is strictly planar along its normal axis:
                // +X/+Z buckets (0, 4) step 1 quantum inward ([qMin - 1, qMax - 1]), -X/-Z buckets
                // (1, 5) keep [qMin, qMax], and tangential/non-axial extents use half-open
                // [qMin, max(qMin, qMax - 1)] so multi-plane vertical clusters never drop outer
                // planes or bleed across integer block boundaries.
                $int qMinX = relOriginX * 2048 + (cast<int32_t>(minQX) - 16384);
                $int qMaxX = relOriginX * 2048 + (cast<int32_t>(maxQX) - 16384);
                $int qMinZ = relOriginZ * 2048 + (cast<int32_t>(minQZ) - 16384);
                $int qMaxZ = relOriginZ * 2048 + (cast<int32_t>(maxQZ) - 16384);
                $int effMinQX = select(qMinX, qMinX - 1, bucket == 0u);
                $int effMaxQX = select(luisa::compute::max(qMinX, qMaxX - 1),
                                       select(qMaxX, qMaxX - 1, bucket == 0u),
                                       (bucket == 0u) | (bucket == 1u));
                $int effMinQZ = select(qMinZ, qMinZ - 1, bucket == 4u);
                $int effMaxQZ = select(luisa::compute::max(qMinZ, qMaxZ - 1),
                                       select(qMaxZ, qMaxZ - 1, bucket == 4u),
                                       (bucket == 4u) | (bucket == 5u));

                auto floorDivQ = [](const Int& q, uint32_t shift) {
                    constexpr int32_t kFloorBiasQ = 1 << 29;
                    return cast<int32_t>((as<uint32_t>(q + kFloorBiasQ)) >> shift) - (kFloorBiasQ >> shift);
                };

                // Level 0: 1.0 m/cell (2048 quanta) relative to AnchorBlock[0, 2].
                $int relOrig0X = params.OriginCell[0] - params.AnchorBlock[0];
                $int relOrig0Z = params.OriginCell[1] - params.AnchorBlock[2];
                $int c0MinX = floorDivQ(effMinQX, 11u);
                $int c0MaxX = floorDivQ(effMaxQX, 11u);
                $int c0MinZ = floorDivQ(effMinQZ, 11u);
                $int c0MaxZ = floorDivQ(effMaxQZ, 11u);
                splatLevel(0u, params.AnchorBlock[0], params.AnchorBlock[2],
                           relOrig0X, relOrig0Z, c0MinX, c0MinZ, c0MaxX, c0MaxZ);

                // Level 1: 2.0 m/cell (4096 quanta). AnchorBlock[0, 2] are always even so / 2 is exact.
                $int anchorCell1X = params.AnchorBlock[0] / 2;
                $int anchorCell1Z = params.AnchorBlock[2] / 2;
                $int relOrig1X = params.OriginCell[2] - anchorCell1X;
                $int relOrig1Z = params.OriginCell[3] - anchorCell1Z;
                $int c1MinX = floorDivQ(effMinQX, 12u);
                $int c1MaxX = floorDivQ(effMaxQX, 12u);
                $int c1MinZ = floorDivQ(effMinQZ, 12u);
                $int c1MaxZ = floorDivQ(effMaxQZ, 12u);
                splatLevel(1u, anchorCell1X, anchorCell1Z,
                           relOrig1X, relOrig1Z, c1MinX, c1MinZ, c1MaxX, c1MaxZ);
            };
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanHmapSplatSignature>(target, kernel, out, error);
}

bool CompileTitanHmapResolve(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel2D kernel = [](const Var<TitanHmapParams>& params,
                         BufferVar<uint32_t> dirtyBitset,
                         BufferVar<uint32_t> accumHeights,
                         ImageVar<float> heightClipmap) {
        set_block_size(8u, 8u, 1u);
        $uint2 px = dispatch_id().xy();
        $if((px.x < kTitanHmapAtlasWidth) & (px.y < kTitanHmapAtlasHeight)) {
            $uint level = px.x >> 9u;
            $uint tx = px.x & (kTitanHmapGridDim - 1u);
            $uint ty = px.y;
            $uint bitIdx = level * kTitanHmapCellsPerLevel + ty * kTitanHmapGridDim + tx;
            $bool dirty = (params.FullRebuild != 0u) |
                          ((dirtyBitset.read(bitIdx >> 5u) & (1u << (bitIdx & 31u))) != 0u);
            $if(dirty) {
                $uint slotBase = bitIdx * 2u;
                $uint qSolid = accumHeights.read(slotBase + 0u);
                $uint qCanopy = accumHeights.read(slotBase + 1u);
                $float solidRelY = select(
                    kTitanHmapEmptyHeight,
                    clamp(cast<float>(qSolid) * kTitanHmapHeightInvScale - kTitanHmapHeightBias,
                          kTitanHmapEmptyHeight, 32768.f),
                    qSolid != 0u);
                $float canopyRelY = select(
                    kTitanHmapEmptyHeight,
                    clamp(cast<float>(qCanopy) * kTitanHmapHeightInvScale - kTitanHmapHeightBias,
                          kTitanHmapEmptyHeight, 32768.f),
                    qCanopy != 0u);
                heightClipmap.write(px, make_float4(solidRelY, canopyRelY, 0.f, 1.f));
            };
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanHmapResolveSignature>(target, kernel, out, error);
}

// 16-step height-cone march over the dual-cascade toroidal RG16_FLOAT height clipmap.
// Uses exact integer toroidal cell reads, receiver self-cell exclusion, 3D Z-slab straddling-cell
// top-height coverage checks, deterministic exit-cell / next-cell handoff, and relative linear+quadratic
// marching so mixed VSM-boundary cells never crush under-bridge receivers or skip outer ridges.
Float EvaluateHorizonShadows(const Var<TitanVsmParams>& vsmParams,
                             const Var<TitanShadowResolveParams>& resolveParams,
                             const Float3& camRelPos,
                             const Float3& anchorRelPos,
                             const Float3& lightDir,
                             const Float& ign,
                             const Bool& vsmCovered,
                             const ImageVar<float>& heightClipmap) {
    constexpr uint32_t kSteps = 16u;
    constexpr float kMaxTEnd = 640.0f;
    constexpr float kStandaloneStart = 16.0f;
    constexpr float kLinearMarchSpan = 5.0f;
    constexpr float kCellCrossEps = 0.04f;
    constexpr float kAxisCrossEps = 2.5e-4f;
    // Physical 0.53 deg solar/lunar disk half-angle (0.265 deg = 0.0046251225 rad).
    constexpr float kSunHalfAngleTan = 0.0046251555f;
    constexpr float kSunHalfAngleSin = 0.0046251060f;
    constexpr float kInvStandaloneSteps = 1.0f / static_cast<float>(kSteps);
    constexpr float kInvHandoffMarchSteps = 1.0f / static_cast<float>(kSteps - 2u);

    $float vis = 1.f;
    $uint2 hmapSize = heightClipmap.size();
    $float2 horizVec = make_float2(lightDir.x, lightDir.z);
    $float horizLen = length(horizVec);
    $float rawLightY = select(lightDir.y,
                              resolveParams.HmapCameraRel[3],
                              abs(resolveParams.HmapCameraRel[3]) <= 1.05f);
    $float rawHorizLen = sqrt(luisa::compute::max(1.f - rawLightY * rawLightY, 0.f));
    $if((hmapSize.x >= kTitanHmapAtlasWidth) & (hmapSize.y >= kTitanHmapAtlasHeight) &
        (horizLen >= 0.05f) & (rawHorizLen >= 0.05f) & (rawLightY > -kSunHalfAngleSin)) {
        $float tanElev = rawLightY / luisa::compute::max(rawHorizLen, 1e-4f);
        // Exact tangent sum/difference bounds tan(elev +- 0.265 deg) preserve physical 0.53 deg
        // penumbra width at steep angles; clamping tanLo >= 0 restricts occlusion to the
        // above-horizon solar crescent so flat ground never self-darkens near sunset.
        $float rawTanLo = (tanElev - kSunHalfAngleTan) /
                          luisa::compute::max(1.f + tanElev * kSunHalfAngleTan, 1e-3f);
        $float rawTanHi = (tanElev + kSunHalfAngleTan) /
                          luisa::compute::max(1.f - tanElev * kSunHalfAngleTan, 1e-3f);
        $float tanLo = luisa::compute::max(rawTanLo, 0.f);
        $float tanHi = luisa::compute::max(rawTanHi, tanLo + 1e-5f);

        $float3 relPos = camRelPos + make_float3(resolveParams.HmapCameraRel[0],
                                                 resolveParams.HmapCameraRel[1],
                                                 resolveParams.HmapCameraRel[2]);
        $float3 hmapToVsm = make_float3(vsmParams.CameraRel[0] - resolveParams.HmapCameraRel[0],
                                        vsmParams.CameraRel[1] - resolveParams.HmapCameraRel[1],
                                        vsmParams.CameraRel[2] - resolveParams.HmapCameraRel[2]);
        $float2 horizDir = horizVec / horizLen;
        $float safeDx = select(select(-1e-6f, 1e-6f, horizDir.x >= 0.f), horizDir.x, abs(horizDir.x) > 1e-6f);
        $float safeDz = select(select(-1e-6f, 1e-6f, horizDir.y >= 0.f), horizDir.y, abs(horizDir.y) > 1e-6f);
        $int relOrig0X = resolveParams.HmapOriginCell[0] - resolveParams.HmapAnchorBlock[0];
        $int relOrig0Z = resolveParams.HmapOriginCell[1] - resolveParams.HmapAnchorBlock[2];
        $int anchorCell1X = resolveParams.HmapAnchorBlock[0] / 2;
        $int anchorCell1Z = resolveParams.HmapAnchorBlock[2] / 2;
        $int relOrig1X = resolveParams.HmapOriginCell[2] - anchorCell1X;
        $int relOrig1Z = resolveParams.HmapOriginCell[3] - anchorCell1Z;
        $int rec0X = cast<int32_t>(floor(relPos.x));
        $int rec0Z = cast<int32_t>(floor(relPos.z));
        $int rec1X = cast<int32_t>(floor(relPos.x * 0.5f));
        $int rec1Z = cast<int32_t>(floor(relPos.z * 0.5f));

        auto isCellInL0 = [&](const Int& c0X, const Int& c0Z) {
            return (c0X >= relOrig0X + 1) & (c0X < relOrig0X + static_cast<int32_t>(kTitanHmapGridDim - 1u)) &
                   (c0Z >= relOrig0Z + 1) & (c0Z < relOrig0Z + static_cast<int32_t>(kTitanHmapGridDim - 1u));
        };

        auto advancePastActiveCell = [&](const Float& tCur) {
            $float px = relPos.x + horizDir.x * tCur;
            $float pz = relPos.z + horizDir.y * tCur;
            $int c0X = cast<int32_t>(floor(px));
            $int c0Z = cast<int32_t>(floor(pz));
            $bool inL0 = isCellInL0(c0X, c0Z);
            $int cx = select(cast<int32_t>(floor(px * 0.5f)), c0X, inL0);
            $int cz = select(cast<int32_t>(floor(pz * 0.5f)), c0Z, inL0);
            $float cellSize = select(2.f, 1.f, inL0);
            $float minX = cast<float>(cx) * cellSize;
            $float minZ = cast<float>(cz) * cellSize;
            $float maxX = minX + cellSize;
            $float maxZ = minZ + cellSize;
            $float dtX = select(1e30f,
                                (select(minX - kAxisCrossEps, maxX + kAxisCrossEps, horizDir.x > 0.f) - px) / safeDx,
                                abs(horizDir.x) > 1e-6f);
            $float dtZ = select(1e30f,
                                (select(minZ - kAxisCrossEps, maxZ + kAxisCrossEps, horizDir.y > 0.f) - pz) / safeDz,
                                abs(horizDir.y) > 1e-6f);
            return tCur + luisa::compute::max(0.f, luisa::compute::min(dtX, dtZ)) + kCellCrossEps;
        };

        $float l1MinX = cast<float>((relOrig1X + 1) * 2);
        $float l1MaxX = cast<float>((relOrig1X + static_cast<int32_t>(kTitanHmapGridDim - 1u)) * 2) - 1e-2f;
        $float l1MinZ = cast<float>((relOrig1Z + 1) * 2);
        $float l1MaxZ = cast<float>((relOrig1Z + static_cast<int32_t>(kTitanHmapGridDim - 1u)) * 2) - 1e-2f;
        $float tx0 = (l1MinX - relPos.x) / safeDx;
        $float tx1 = (l1MaxX - relPos.x) / safeDx;
        $float tz0 = (l1MinZ - relPos.z) / safeDz;
        $float tz1 = (l1MaxZ - relPos.z) / safeDz;
        $bool xParallelInside = (relPos.x >= l1MinX) & (relPos.x <= l1MaxX);
        $bool zParallelInside = (relPos.z >= l1MinZ) & (relPos.z <= l1MaxZ);
        $float tEnterX = select(select(1e30f, -1e30f, xParallelInside),
                                luisa::compute::min(tx0, tx1),
                                abs(horizDir.x) > 1e-6f);
        $float tExitX = select(select(-1e30f, 1e30f, xParallelInside),
                               luisa::compute::max(tx0, tx1),
                               abs(horizDir.x) > 1e-6f);
        $float tEnterZ = select(select(1e30f, -1e30f, zParallelInside),
                                luisa::compute::min(tz0, tz1),
                                abs(horizDir.y) > 1e-6f);
        $float tExitZ = select(select(-1e30f, 1e30f, zParallelInside),
                               luisa::compute::max(tz0, tz1),
                               abs(horizDir.y) > 1e-6f);
        $float tBoxEnter = luisa::compute::max(tEnterX, tEnterZ);
        $float tBoxExit = luisa::compute::min(tExitX, tExitZ);
        $float tEnd = luisa::compute::min(kMaxTEnd, luisa::compute::max(tBoxExit, 0.f));

        $float3 fwd = make_float3(vsmParams.LightForward[0], vsmParams.LightForward[1], vsmParams.LightForward[2]);
        $float slabMinLz = 0.f;
        $float t0 = kStandaloneStart;
        $float t1 = kStandaloneStart;
        $bool useVsmHandoff = vsmCovered & (vsmParams.CascadeCount > 0u);
        $if(useVsmHandoff) {
            $uint outer = luisa::compute::min(vsmParams.CascadeCount, kTitanVsmMaxCascades) - 1u;
            $float outerPageSize = 2.f;
            $float outerInvPageSize = 0.5f;
            $float outerRadius = resolveParams.VsmOuterRadius;
            $float outerZOrigin = 0.f;
            ReadCascadeBounds(vsmParams, outer, outerPageSize, outerInvPageSize, outerRadius, outerZOrigin);
            // Along +lightDir (-fwd), orthographic VSM (lx, ly) is invariant; static 3D coverage
            // terminates at the sun-side Z slab (lz = outerZOrigin - ZHalfExtent). Advance step 0
            // past both the slab exit and the receiver's own height cell, anchor deterministic step 1
            // in the immediately following unsampled cell, and distribute steps 2..15 across the
            // remaining active L1 clipmap span [t1, tEnd] with linear+quadratic increments.
            slabMinLz = outerZOrigin - vsmParams.ZHalfExtent;
            $float sSlabExit = luisa::compute::max(0.f, dot(anchorRelPos, fwd) - slabMinLz);
            $float vsmSlabHorizReach = sSlabExit * horizLen;
            t0 = vsmSlabHorizReach + kCellCrossEps;
            for (uint32_t adv = 0u; adv < 2u; ++adv) {
                $float px0 = relPos.x + horizDir.x * t0;
                $float pz0 = relPos.z + horizDir.y * t0;
                $int c0X0 = cast<int32_t>(floor(px0));
                $int c0Z0 = cast<int32_t>(floor(pz0));
                $bool inL0_0 = isCellInL0(c0X0, c0Z0);
                $int c1X0 = cast<int32_t>(floor(px0 * 0.5f));
                $int c1Z0 = cast<int32_t>(floor(pz0 * 0.5f));
                $bool isRecCell = select((c1X0 == rec1X) & (c1Z0 == rec1Z),
                                         (c0X0 == rec0X) & (c0Z0 == rec0Z),
                                         inL0_0);
                $if(isRecCell) {
                    t0 = advancePastActiveCell(t0);
                };
            }
            $float px0Final = relPos.x + horizDir.x * t0;
            $float pz0Final = relPos.z + horizDir.y * t0;
            $int t0C0X = cast<int32_t>(floor(px0Final));
            $int t0C0Z = cast<int32_t>(floor(pz0Final));
            $bool t0InL0 = isCellInL0(t0C0X, t0C0Z);
            $int t0C1X = cast<int32_t>(floor(px0Final * 0.5f));
            $int t0C1Z = cast<int32_t>(floor(pz0Final * 0.5f));
            t1 = advancePastActiveCell(t0);
            $float px1 = relPos.x + horizDir.x * t1;
            $float pz1 = relPos.z + horizDir.y * t1;
            $int c0X1 = cast<int32_t>(floor(px1));
            $int c0Z1 = cast<int32_t>(floor(pz1));
            $bool inL0_1 = isCellInL0(c0X1, c0Z1);
            $int c1X1 = cast<int32_t>(floor(px1 * 0.5f));
            $int c1Z1 = cast<int32_t>(floor(pz1 * 0.5f));
            $bool sameActiveCell = (inL0_1 == t0InL0) &
                                   select((c1X1 == t0C1X) & (c1Z1 == t0C1Z),
                                          (c0X1 == t0C0X) & (c0Z1 == t0C0Z),
                                          inL0_1);
            $if(sameActiveCell) {
                t1 = advancePastActiveCell(t1);
            };
        };

        auto isHeightOutsideVsmSlab = [&](const Float& minX, const Float& minZ,
                                          const Float& maxX, const Float& maxZ,
                                          const Float& hRel) {
            $float hErr = abs(hRel) * (1.f / 2048.f) + 0.02f;
            $float hConservative = select(hRel + hErr, hRel - hErr, fwd.y < 0.f);
            $float nearX = select(minX, maxX, fwd.x >= 0.f) + hmapToVsm.x;
            $float nearZ = select(minZ, maxZ, fwd.z >= 0.f) + hmapToVsm.z;
            $float maxCellTopLz = nearX * fwd.x + (hConservative + hmapToVsm.y) * fwd.y + nearZ * fwd.z;
            return maxCellTopLz < (slabMinLz - 0.02f);
        };

        $bool needMarch = (tBoxExit >= tBoxEnter) & (tBoxEnter <= tEnd) & (tBoxExit >= t0) & (t0 <= tEnd);
        $if(needMarch & (relPos.y + t0 * tanLo <= 32768.f)) {
            $float tMarchStart = select(kStandaloneStart, t1, useVsmHandoff);
            $float marchSpan = luisa::compute::max(tEnd - tMarchStart, 0.f);
            $float linearSpan = luisa::compute::min(kLinearMarchSpan, marchSpan);
            $float quadSpan = marchSpan - linearSpan;
            $float baseY = relPos.y + 0.35f;

            for (uint32_t step = 0u; step < kSteps; ++step) {
                $float t = t0;
                if (step == 0u) {
                    $if(!useVsmHandoff) {
                        $float u0 = ign * kInvStandaloneSteps;
                        t = tMarchStart + linearSpan * u0 + quadSpan * (u0 * u0);
                    };
                } else if (step == 1u) {
                    $if(useVsmHandoff) {
                        t = t1;
                    }
                    $else {
                        $float u1 = (1.f + ign) * kInvStandaloneSteps;
                        t = tMarchStart + linearSpan * u1 + quadSpan * (u1 * u1);
                    };
                } else {
                    $float u = select(
                        (static_cast<float>(step) + ign) * kInvStandaloneSteps,
                        (static_cast<float>(step - 2u) + ign) * kInvHandoffMarchSteps,
                        useVsmHandoff);
                    t = tMarchStart + linearSpan * u + quadSpan * (u * u);
                }

                $if(t <= tEnd) {
                    $float sx = relPos.x + horizDir.x * t;
                    $float sz = relPos.z + horizDir.y * t;

                    $float2 hSample = make_float2(kTitanHmapEmptyHeight, kTitanHmapEmptyHeight);
                    $int c0X = cast<int32_t>(floor(sx));
                    $int c0Z = cast<int32_t>(floor(sz));
                    $bool inL0 = isCellInL0(c0X, c0Z);
                    $float cellMinX = 0.f;
                    $float cellMinZ = 0.f;
                    $float cellMaxX = 0.f;
                    $float cellMaxZ = 0.f;
                    $if(inL0) {
                        cellMinX = cast<float>(c0X);
                        cellMinZ = cast<float>(c0Z);
                        cellMaxX = cellMinX + 1.f;
                        cellMaxZ = cellMinZ + 1.f;
                        $if((c0X != rec0X) | (c0Z != rec0Z)) {
                            $uint tx = (as<uint32_t>(resolveParams.HmapAnchorBlock[0]) + as<uint32_t>(c0X)) & (kTitanHmapGridDim - 1u);
                            $uint ty = (as<uint32_t>(resolveParams.HmapAnchorBlock[2]) + as<uint32_t>(c0Z)) & (kTitanHmapGridDim - 1u);
                            hSample = heightClipmap.read(make_uint2(tx, ty)).xy();
                        };
                    }
                    $else {
                        $int c1X = cast<int32_t>(floor(sx * 0.5f));
                        $int c1Z = cast<int32_t>(floor(sz * 0.5f));
                        cellMinX = cast<float>(c1X) * 2.f;
                        cellMinZ = cast<float>(c1Z) * 2.f;
                        cellMaxX = cellMinX + 2.f;
                        cellMaxZ = cellMinZ + 2.f;
                        $bool inL1 = (c1X >= relOrig1X + 1) & (c1X < relOrig1X + static_cast<int32_t>(kTitanHmapGridDim - 1u)) &
                                     (c1Z >= relOrig1Z + 1) & (c1Z < relOrig1Z + static_cast<int32_t>(kTitanHmapGridDim - 1u));
                        $if(inL1 & ((c1X != rec1X) | (c1Z != rec1Z))) {
                            $uint tx = kTitanHmapGridDim +
                                       ((as<uint32_t>(anchorCell1X) + as<uint32_t>(c1X)) & (kTitanHmapGridDim - 1u));
                            $uint ty = (as<uint32_t>(anchorCell1Z) + as<uint32_t>(c1Z)) & (kTitanHmapGridDim - 1u);
                            hSample = heightClipmap.read(make_uint2(tx, ty)).xy();
                        };
                    };

                    $float solidH = hSample.x;
                    $float canopyH = hSample.y;
                    $if(solidH > -16000.f) {
                        $if((!useVsmHandoff) | isHeightOutsideVsmSlab(cellMinX, cellMinZ, cellMaxX, cellMaxZ, solidH)) {
                            $float slopeSolid = (solidH - baseY) / t;
                            $float visSolid = 1.f - smoothstep(tanLo, tanHi, slopeSolid);
                            vis = luisa::compute::min(vis, visSolid);
                        };
                    };
                    $if(canopyH > solidH + 0.01f) {
                        $if((!useVsmHandoff) | isHeightOutsideVsmSlab(cellMinX, cellMinZ, cellMaxX, cellMaxZ, canopyH)) {
                            $float slopeCanopy = (canopyH - baseY) / t;
                            $float visCanopy = lerp(0.15f, 1.f, 1.f - smoothstep(tanLo, tanHi, slopeCanopy));
                            vis = luisa::compute::min(vis, visCanopy);
                        };
                    };
                };
            }
        };
    };
    return vis;
}

bool CompileTitanShadowResolve(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel2D kernel = [](const Var<TitanVsmParams>& vsmParams,
                         const Var<TitanShadowResolveParams>& resolveParams,
                         ImageVar<uint32_t> gbufferB,
                         ImageVar<uint32_t> gbufferC,
                         ImageVar<float> mainDepth,
                         ImageVar<uint32_t> tileMaskTex,
                         BufferVar<uint32_t> pageTable,
                         ImageVar<float> staticAtlas,
                         ImageVar<float> dynamicAtlas,
                         ImageVar<float> heightClipmap,
                         ImageVar<float> outShadowMask) {
        set_block_size(8u, 8u, 1u);
        auto loadMat4 = MakeLoadMat4Callable();
        $uint2 px = dispatch_id().xy();
        $if((px.x < vsmParams.ScreenWidth) & (px.y < vsmParams.ScreenHeight)) {
            $uint2 tileCoord = px >> 3u;
            $uint2 tileSz = tileMaskTex.size();
            $uint tileMask = tileMaskTex.read(make_uint2(
                                                  luisa::compute::min(tileCoord.x, luisa::compute::max(tileSz.x, 1u) - 1u),
                                                  luisa::compute::min(tileCoord.y, luisa::compute::max(tileSz.y, 1u) - 1u)))
                                 .x;

            $float depth = mainDepth.read(px).x;
            $bool hasLight = vsmParams.Active != 0u;
            $bool tileHasSurface = (tileMask & (~kTitanTileSky)) != 0u;
            $if((!tileHasSurface) | (depth <= 0.f) | (!hasLight)) {
                outShadowMask.write(px, make_float4(1.f, 1.f, 0.f, 1.f));
            }
            $else {
                $uint flags = (gbufferC.read(px).y >> 4u) & 0xFu;
                $if((flags & kTitanSurfaceValid) == 0u) {
                    outShadowMask.write(px, make_float4(1.f, 1.f, 0.f, 1.f));
                }
                $else {
                    $float4x4 invProj = loadMat4(vsmParams.InvProj);
                    $float4x4 invRot = loadMat4(vsmParams.InvViewRot);
                    $float2 uv = (make_float2(px) + 0.5f) /
                                 make_float2(cast<float>(vsmParams.ScreenWidth), cast<float>(vsmParams.ScreenHeight));
                    $float2 ndc = uv * 2.f - 1.f;
                    $float4 viewH = invProj * make_float4(ndc.x, ndc.y, depth, 1.f);
                    $if(abs(viewH.w) <= 1e-6f) {
                        outShadowMask.write(px, make_float4(1.f, 1.f, 0.f, 1.f));
                    }
                    $else {
                        $float3 viewPos = viewH.xyz() / viewH.w;
                        $float3 camRelPos = (invRot * make_float4(viewPos, 0.f)).xyz();
                        $float3 anchorRelPos = camRelPos + make_float3(vsmParams.CameraRel[0], vsmParams.CameraRel[1], vsmParams.CameraRel[2]);
                        $float3 nGeom = DecodeOct8Packed(gbufferB.read(px).z);
                        $float3 lightDir = -make_float3(vsmParams.LightForward[0], vsmParams.LightForward[1], vsmParams.LightForward[2]);
                        $float ign = InterleavedGradientNoise(px);
                        $float phi = ign * (2.f * kPi);

                        $float vsmVis = 1.f;
                        $bool hasStatic360 = (resolveParams.HmapAnchorBlock[3] & 1) != 0;
                        $bool vsmCovered = false;
                        $if(resolveParams.EnableVsm != 0u) {
                            $float sampled = SampleVsmShadowPcss(
                                vsmParams, anchorRelPos, nGeom, lightDir, phi, resolveParams.EnablePcss,
                                pageTable, staticAtlas, dynamicAtlas);
                            vsmCovered = hasStatic360 & (sampled >= 0.f);
                            vsmVis = select(sampled, 1.f, sampled < 0.f);
                        };

                        $float contactVis = 1.f;
                        $if(resolveParams.EnableContactShadows != 0u) {
                            $float4x4 proj = loadMat4(resolveParams.Proj);
                            $float3 lightDirCam = make_float3(
                                resolveParams.LightDirCam[0],
                                resolveParams.LightDirCam[1],
                                resolveParams.LightDirCam[2]);
                            // invRot is orthonormal (viewRot^T), so transpose-transform nGeom to view space cleanly.
                            $float3 nGeomCam = normalize(make_float3(
                                dot(invRot[0].xyz(), nGeom),
                                dot(invRot[1].xyz(), nGeom),
                                dot(invRot[2].xyz(), nGeom)));
                            contactVis = EvaluateContactShadows(
                                proj, invProj, viewPos, nGeomCam, lightDirCam, ign,
                                vsmParams.ScreenWidth, vsmParams.ScreenHeight, mainDepth);
                        };

                        $float horizonVis = 1.f;
                        $if(resolveParams.EnableHorizonShadows != 0u) {
                            horizonVis = EvaluateHorizonShadows(
                                vsmParams, resolveParams, camRelPos, anchorRelPos, lightDir, ign, vsmCovered, heightClipmap);
                        };

                        $float combinedVis = luisa::compute::min(luisa::compute::min(vsmVis, contactVis), horizonVis);
                        outShadowMask.write(px, make_float4(combinedVis, contactVis, 0.f, 1.f));
                    };
                };
            };
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanShadowResolveSignature>(target, kernel, out, error);
}

}  // namespace

compiler::LuisaComputeShaderDesc<TitanVsmInvalidateSignature> TitanVsmInvalidateShaderDesc() noexcept {
    return {"luciora:titan/vsm_invalidate", &CompileTitanVsmInvalidate};
}

compiler::LuisaComputeShaderDesc<TitanVsmMarkPagesSignature> TitanVsmMarkPagesShaderDesc() noexcept {
    return {"luciora:titan/vsm_mark_pages", &CompileTitanVsmMarkPages};
}

compiler::LuisaComputeShaderDesc<TitanVsmMarkRigidSignature> TitanVsmMarkRigidShaderDesc() noexcept {
    return {"luciora:titan/vsm_mark_rigid", &CompileTitanVsmMarkRigid};
}

compiler::LuisaComputeShaderDesc<TitanVsmAllocSignature> TitanVsmAllocShaderDesc() noexcept {
    return {"luciora:titan/vsm_alloc", &CompileTitanVsmAlloc};
}

compiler::LuisaRasterShaderDesc<TitanVsmClearSignature> TitanVsmClearShaderDesc() noexcept {
    return {"luciora:titan/vsm_clear", &CompileTitanVsmClear};
}

compiler::LuisaComputeShaderDesc<TitanVsmCull360Signature> TitanVsmCull360ShaderDesc() noexcept {
    return {"luciora:titan/vsm_cull_360", &CompileTitanVsmCull360};
}

compiler::LuisaRasterShaderDesc<TitanVsmStaticSolidSignature> TitanVsmStaticSolidShaderDesc() noexcept {
    return {"luciora:titan/vsm_static_solid", &CompileTitanVsmStaticSolid};
}

compiler::LuisaRasterShaderDesc<TitanVsmStaticCutoutSignature> TitanVsmStaticCutoutShaderDesc(uint32_t filterMode) noexcept {
    switch (filterMode) {
        case 0u: return {"luciora:titan/vsm_static_cutout_f0", [](const auto& t, auto& o, auto& e) { return CompileTitanVsmStaticCutout(t, 0u, o, e); }};
        case 1u: return {"luciora:titan/vsm_static_cutout_f1", [](const auto& t, auto& o, auto& e) { return CompileTitanVsmStaticCutout(t, 1u, o, e); }};
        case 2u: return {"luciora:titan/vsm_static_cutout_f2", [](const auto& t, auto& o, auto& e) { return CompileTitanVsmStaticCutout(t, 2u, o, e); }};
        default: return {"luciora:titan/vsm_static_cutout_f3", [](const auto& t, auto& o, auto& e) { return CompileTitanVsmStaticCutout(t, 3u, o, e); }};
    }
}

compiler::LuisaComputeShaderDesc<TitanVsmCullDynamicSignature> TitanVsmCullDynamicShaderDesc() noexcept {
    return {"luciora:titan/vsm_cull_dynamic", &CompileTitanVsmCullDynamic};
}

compiler::LuisaRasterShaderDesc<TitanVsmDynamicSolidSignature> TitanVsmDynamicSolidShaderDesc() noexcept {
    return {"luciora:titan/vsm_dynamic_solid", &CompileTitanVsmDynamicSolid};
}

compiler::LuisaRasterShaderDesc<TitanVsmDynamicCutoutSignature> TitanVsmDynamicCutoutShaderDesc(bool linear) noexcept {
    if (linear) {
        return {"luciora:titan/vsm_dynamic_cutout_lin", [](const auto& t, auto& o, auto& e) { return CompileTitanVsmDynamicCutout(t, true, o, e); }};
    }
    return {"luciora:titan/vsm_dynamic_cutout", [](const auto& t, auto& o, auto& e) { return CompileTitanVsmDynamicCutout(t, false, o, e); }};
}

compiler::LuisaComputeShaderDesc<TitanVsmClampUintSignature> TitanVsmClampUintShaderDesc() noexcept {
    return {"luciora:titan/vsm_clamp_uint", &CompileTitanVsmClampUint};
}

compiler::LuisaComputeShaderDesc<TitanVsmZeroIndirectSignature> TitanVsmZeroIndirectShaderDesc() noexcept {
    return {"luciora:titan/vsm_zero_indirect", &CompileTitanVsmZeroIndirect};
}

compiler::LuisaComputeShaderDesc<TitanVsmProbeSignature> TitanVsmProbeShaderDesc() noexcept {
    return {"luciora:titan/vsm_probe", &CompileTitanVsmProbe};
}

compiler::LuisaComputeShaderDesc<TitanHmapClearSignature> TitanHmapClearShaderDesc() noexcept {
    return {"luciora:titan/hmap_clear", &CompileTitanHmapClear};
}

compiler::LuisaComputeShaderDesc<TitanHmapSplatSignature> TitanHmapSplatShaderDesc() noexcept {
    return {"luciora:titan/hmap_splat", &CompileTitanHmapSplat};
}

compiler::LuisaComputeShaderDesc<TitanHmapResolveSignature> TitanHmapResolveShaderDesc() noexcept {
    return {"luciora:titan/hmap_resolve", &CompileTitanHmapResolve};
}

compiler::LuisaComputeShaderDesc<TitanShadowResolveSignature> TitanShadowResolveShaderDesc() noexcept {
    return {"luciora:titan/shadow_resolve", &CompileTitanShadowResolve};
}

}  // namespace luciora::shaders
