#include "shader/titan_shadow_shaders.h"

#include "builtin_shader_common.h"
#include "compiler/luisa_dsl_compile.h"

#include <array>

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
LUISA_STRUCT(luciora::shaders::TitanVsmDynamicBatchParams, InstanceCount, MaxDynPairs, IndexCount, AlphaCutoff){};
LUISA_STRUCT(luciora::shaders::TitanVsmProbeParams, PointCount, Bias, Pad){};
LUISA_STRUCT(luciora::shaders::TitanVsmProbePoint, X, Y, Z, Pad){};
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

            $if(params.FullInvalidate != 0u) {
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
                        $if((params.DirtyBoxCount != 0u) & ((entry & kTitanVsmPageHasStatic) != 0u)) {
                            $float pMinX = cast<float>(wx) * pageSize;
                            $float pMaxX = pMinX + pageSize;
                            $float pMinY = cast<float>(wy) * pageSize;
                            $float pMaxY = pMinY + pageSize;
                            $float pMinZ = zOrigin - params.ZHalfExtent;
                            $float pMaxZ = zOrigin + params.ZHalfExtent;
                            $bool hitDirty = false;
                            for (const auto& i : dynamic_range(params.DirtyBoxCount)) {
                                Var<TitanVsmLightBox> box = dirtyBoxes.read(i);
                                $bool ov = (box.MaxX >= pMinX) & (box.MinX <= pMaxX) &
                                           (box.MaxY >= pMinY) & (box.MinY <= pMaxY) &
                                           (box.MaxZ >= pMinZ) & (box.MinZ <= pMaxZ);
                                hitDirty = hitDirty | ov;
                            }
                            $if(hitDirty) {
                                entry = (entry & (~kTitanVsmPageResidentClean)) | kTitanVsmPageDirty;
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
                                $uint tx = as<uint32_t>(wx) & 15u;
                                $uint ty = as<uint32_t>(wy) & 15u;
                                $uint vPage = c * kTitanVsmPagesPerCascade + ty * kTitanVsmGridDim + tx;
                                pageRequestFlags.atomic(vPage).fetch_or(1u);
                                $float u = (fx - cast<float>(originX)) * (1.f / 16.f);
                                $float v = (fy - cast<float>(originY)) * (1.f / 16.f);
                                $float edgeDist = luisa::compute::min(luisa::compute::min(u, 1.f - u),
                                                                      luisa::compute::min(v, 1.f - v));
                                markNext = (edgeDist < 0.15f) & (c + 1u < params.CascadeCount);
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
                        $int wx = SafePageFloor(lx * invPageSize, originX);
                        $int wy = SafePageFloor(ly * invPageSize, originY);
                        $bool insideNext = (wx >= originX) & (wx < originX + 16) &
                                           (wy >= originY) & (wy < originY + 16) &
                                           (abs(lz - zOrigin) <= params.ZHalfExtent);
                        $if(insideNext) {
                            $uint tx = as<uint32_t>(wx) & 15u;
                            $uint ty = as<uint32_t>(wy) & 15u;
                            $uint vPage = nextCascade * kTitanVsmPagesPerCascade + ty * kTitanVsmGridDim + tx;
                            pageRequestFlags.atomic(vPage).fetch_or(1u);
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
        // [0]=freeCount, [1]=freeHead, [2]=dirtyCount, [3]=dynCount, [4]=reqCount, [5]=hitCount
        Shared<uint32_t> counters{6u};

        $uint tid = thread_id().x;
        $if(tid < 6u) {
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

        // Round 2: cached physical pages whose owning virtual page is not requested this frame.
        for (uint32_t k = 0u; k < 4u; ++k) {
            $uint phys = tid + k * 256u;
            $if(phys < params.StaticPhysPageCount) {
                $uint owner = physMeta.read(phys).X;
                $if(owner != kInvalidOwner) {
                    $uint reqFlags = select(0u, pageRequestFlags.read(owner), owner < kTitanVsmMaxVirtualPages);
                    $if((reqFlags & 1u) == 0u) {
                        $uint dst = counters.atomic(0u).fetch_add(1u);
                        freeList[dst] = phys;
                    };
                };
            };
        }
        sync_block();

        // Assign/reuse static physical pages and dynamic overlay pages for every requested virtual page.
        $uint totalFree = counters[0u];
        for (uint32_t k = 0u; k < 4u; ++k) {
            $uint vPage = tid + k * 256u;
            $uint reqFlags = pageRequestFlags.read(vPage);
            $if((reqFlags & 1u) != 0u) {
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

                // Allocate a dynamic overlay slot only after confirming a static physical page exists.
                $if(hasStatic) {
                    $uint dynBits = 0u;
                    $if((reqFlags & 2u) != 0u) {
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
                    pageTable.write(vPage, kTitanVsmPageHasStatic | kTitanVsmPageResidentClean |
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
        $uint srcIdx = dispatch_id().x;
        $uint totalCandidates = params.SolidCandidateCount + params.CutoutCandidateCount;
        $if((dirtyTotal != 0u) & (srcIdx < totalCandidates)) {
            $bool isCutout = srcIdx >= params.SolidCandidateCount;
            $uint countIdx = select(0u, 1u, isCutout);
            $uint baseOff = select(0u, params.SolidDrawCap, isCutout);
            $uint cap = select(params.SolidDrawCap, params.CutoutDrawCap, isCutout);

            Var<TitanClusterInstanceData> cl = candidateClusters.read(srcIdx);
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
                                        $uint ptEntry = pageTable.read(vPage);
                                        $if((ptEntry & kTitanVsmPageHasStatic) != 0u) {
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
            $uint v0 = targetBuf.read(params.Index0);
            targetBuf.write(params.Index0, luisa::compute::min(v0, params.Cap0));
            $if(params.Index1 != params.Index0) {
                $uint v1 = targetBuf.read(params.Index1);
                targetBuf.write(params.Index1, luisa::compute::min(v1, params.Cap1));
            };
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanVsmClampUintSignature>(target, kernel, out, error);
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

compiler::LuisaComputeShaderDesc<TitanVsmProbeSignature> TitanVsmProbeShaderDesc() noexcept {
    return {"luciora:titan/vsm_probe", &CompileTitanVsmProbe};
}

}  // namespace luciora::shaders
