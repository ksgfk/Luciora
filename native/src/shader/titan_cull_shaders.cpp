#include "shader/titan_cull_shaders.h"

#include "builtin_shader_common.h"
#include "compiler/luisa_dsl_compile.h"

LUISA_STRUCT(luciora::shaders::TitanClusterCullParams,
             Projection, ViewRotation, PrevProjection, PrevViewRotation,
             FrustumPlanes,
             CameraBlock, SolidCandidateCount,
             CameraFraction, CutoutCandidateCount,
             PrevCameraOffset, HasPrevHiZ,
             ScreenWidth, ScreenHeight, PrevWidth, PrevHeight,
             PrevHiZMipCount, Flags, Pad){};
LUISA_STRUCT(luciora::shaders::TitanClusterCullP2Params,
             Projection, ViewRotation,
             CameraBlock, SolidCandidateCount,
             CameraFraction, CutoutCandidateCount,
             ScreenWidth, ScreenHeight, HiZMipCount, Flags){};
LUISA_STRUCT(luciora::shaders::TitanHiZMip0Params, Width, Height, Pad){};
LUISA_STRUCT(luciora::shaders::TitanHiZMipParams, SrcWidth, SrcHeight, DstWidth, DstHeight){};

namespace luciora::shaders {
namespace {

using namespace luisa::compute;  // NOLINT(google-build-using-namespace)

constexpr float kClusterQuantPad = 1.0f / 1024.0f;
constexpr float kSubpixelSnapEps = 1.0f / 256.0f;
constexpr float kHiZDepthBias = 1.0e-5f;

// Returns true only when the projected box lies strictly inside the frustum [0,1]^2 UV bounds
// and its closest Reverse-Z corner is strictly behind all 4 covering texels of the conservative min Hi-Z.
Bool TestBoxOccludedByHiZ(const Float3& bMin,
                        const Float3& bMax,
                        const Float4x4& proj,
                        const Float4x4& viewRot,
                        const ImageVar<float>& hiZTex,
                        const UInt& hiZWidth,
                        const UInt& hiZHeight,
                        const UInt& hiZMipCount) {
    $bool allInside = true;
    $float2 uvMin = make_float2(1.f);
    $float2 uvMax = make_float2(0.f);
    $float maxZ = 0.f;
    for (uint32_t c = 0u; c < 8u; ++c) {
        $float3 corner = make_float3(
            (c & 1u) != 0u ? bMax.x : bMin.x,
            (c & 2u) != 0u ? bMax.y : bMin.y,
            (c & 4u) != 0u ? bMax.z : bMin.z);
        // Compute matches Vulkan Y-down clip space on both D3D12 and Vulkan (never flip clip.y here).
        $float4 clip = proj * (viewRot * make_float4(corner, 1.f));
        allInside = allInside & (clip.w > 1e-4f) & (clip.z >= 0.f) & (clip.z <= clip.w);
        $float invW = 1.f / luisa::compute::max(abs(clip.w), 1e-4f);
        $float2 uv = (clip.xy() * invW) * 0.5f + 0.5f;
        $float z = clip.z * invW;
        uvMin = luisa::compute::min(uvMin, uv);
        uvMax = luisa::compute::max(uvMax, uv);
        maxZ = luisa::compute::max(maxZ, z);
    }
    $bool inUv = allInside & (uvMin.x >= 0.f) & (uvMin.y >= 0.f) & (uvMax.x <= 1.f) & (uvMax.y <= 1.f);
    $bool occluded = false;
    $if(inUv & (hiZMipCount > 0u) & (hiZWidth > 0u) & (hiZHeight > 0u)) {
        $float spanX = (uvMax.x - uvMin.x) * cast<float>(hiZWidth);
        $float spanY = (uvMax.y - uvMin.y) * cast<float>(hiZHeight);
        $float spanPx = luisa::compute::max(spanX, spanY);
        $uint mip = cast<uint32_t>(clamp(ceil(log2(luisa::compute::max(spanPx, 1.f))), 0.f, cast<float>(hiZMipCount - 1u)));
        $uint2 baseSize = make_uint2(hiZWidth, hiZHeight);
        $uint2 mipSize = luisa::compute::max(make_uint2(1u), baseSize >> mip);
        $uint2 tMin = clamp(make_uint2(floor(uvMin * make_float2(mipSize))), make_uint2(0u), mipSize - 1u);
        $uint2 tMax = clamp(make_uint2(floor(uvMax * make_float2(mipSize))), make_uint2(0u), mipSize - 1u);
        $while(((tMax.x > tMin.x + 1u) | (tMax.y > tMin.y + 1u)) & (mip + 1u < hiZMipCount)) {
            mip += 1u;
            mipSize = luisa::compute::max(make_uint2(1u), baseSize >> mip);
            tMin = clamp(make_uint2(floor(uvMin * make_float2(mipSize))), make_uint2(0u), mipSize - 1u);
            tMax = clamp(make_uint2(floor(uvMax * make_float2(mipSize))), make_uint2(0u), mipSize - 1u);
        };
        $float2 invMipSz = 1.f / make_float2(mipSize);
        $float lod = cast<float>(mip);
        $float2 uvMinF = (make_float2(tMin) + 0.5f) * invMipSz;
        $float2 uvMaxF = (make_float2(tMax) + 0.5f) * invMipSz;
        $float d00 = hiZTex.sample(make_float2(uvMinF.x, uvMinF.y), lod, SamplerFilter::POINT, SamplerAddress::EDGE).x;
        $float d10 = hiZTex.sample(make_float2(uvMaxF.x, uvMinF.y), lod, SamplerFilter::POINT, SamplerAddress::EDGE).x;
        $float d01 = hiZTex.sample(make_float2(uvMinF.x, uvMaxF.y), lod, SamplerFilter::POINT, SamplerAddress::EDGE).x;
        $float d11 = hiZTex.sample(make_float2(uvMaxF.x, uvMaxF.y), lod, SamplerFilter::POINT, SamplerAddress::EDGE).x;
        $float hizFar = luisa::compute::min(luisa::compute::min(d00, d10), luisa::compute::min(d01, d11));
        occluded = (maxZ + kHiZDepthBias) < hizFar;
    };
    return occluded;
}

void EmitSurvivingCluster(const UInt& isCutoutU,
                          const UInt& solidCandidateCount,
                          const UInt& quadCount,
                          const Var<TitanClusterInstanceData>& cl,
                          BufferVar<TitanClusterInstanceData>& outClusters,
                          BufferVar<uint32_t>& outIndirectWords,
                          BufferVar<uint32_t>& outCounts) {
    $uint localSlot = outCounts.atomic(isCutoutU).fetch_add(1u);
    $uint dstSlot = select(localSlot, solidCandidateCount + localSlot, isCutoutU != 0u);
    // Preserve original ClusterIdPlusOne (= srcIdx + 1u) so VisBufferResolve indexes CandidateClusters directly.
    outClusters.write(dstSlot, cl);
    $uint argBase = dstSlot * 5u;
    outIndirectWords.write(argBase + 0u, quadCount * 6u);
    outIndirectWords.write(argBase + 1u, 1u);
    outIndirectWords.write(argBase + 2u, 0u);
    outIndirectWords.write(argBase + 3u, 0u);
    outIndirectWords.write(argBase + 4u, dstSlot);
}

bool CompileTitanClusterCullP1(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel1D kernel = [](const Var<TitanClusterCullParams>& params,
                         BindlessVar heap,
                         BufferVar<TitanClusterInstanceData> candidateClusters,
                         ImageVar<float> prevHiZ,
                         BufferVar<TitanClusterInstanceData> outClusters,
                         BufferVar<uint32_t> outIndirectWords,
                         BufferVar<uint32_t> outCounts,
                         BufferVar<uint32_t> phase2Queue) {
        set_block_size(64u);
        auto loadMat4 = MakeLoadMat4Callable();
        $uint srcIdx = dispatch_id().x;
        $uint totalCandidates = params.SolidCandidateCount + params.CutoutCandidateCount;
        $if(srcIdx < totalCandidates) {
            $bool isCutout = srcIdx >= params.SolidCandidateCount;
            Var<TitanClusterInstanceData> cl = candidateClusters.read(srcIdx);
            $uint4 entry = heap.buffer<uint4>(cl.PageSlot).read(cl.ClusterTexelOffset);

            $uint minQX = entry.x & 0xFFFFu;
            $uint minQY = entry.x >> 16u;
            $uint minQZ = entry.y & 0xFFFFu;
            $uint maxQX = entry.y >> 16u;
            $uint maxQY = entry.z & 0xFFFFu;
            $uint maxQZ = entry.z >> 16u;
            $uint quadCount = ((entry.w >> 20u) & 0x3Fu) + 1u;
            $uint bucket = (entry.w >> 26u) & 0x3Fu;

            $float3 minLocal = make_float3(cast<float>(minQX), cast<float>(minQY), cast<float>(minQZ)) * (1.f / 2048.f) - 8.f - kClusterQuantPad;
            $float3 maxLocal = make_float3(cast<float>(maxQX), cast<float>(maxQY), cast<float>(maxQZ)) * (1.f / 2048.f) - 8.f + kClusterQuantPad;
            $float3 relOrigin = make_float3(
                cast<float>(cl.Origin[0] - params.CameraBlock[0]) - params.CameraFraction[0],
                cast<float>(cl.Origin[1] - params.CameraBlock[1]) - params.CameraFraction[1],
                cast<float>(cl.Origin[2] - params.CameraBlock[2]) - params.CameraFraction[2]);
            $float3 bMin = relOrigin + minLocal;
            $float3 bMax = relOrigin + maxLocal;

            $bool culled = false;

            // 1. Exact 6-axis backface culling matching VisibleScene::Mask and FaceBuckets.direction.
            $if(((params.Flags & kTitanCullBackface) != 0u) & (bucket < 6u)) {
                $bool back = false;
                switch_(bucket)
                    .case_(0u, [&] { back = bMin.x > 0.f; })
                    .case_(1u, [&] { back = bMax.x < 0.f; })
                    .case_(2u, [&] { back = bMin.y > 0.f; })
                    .case_(3u, [&] { back = bMax.y < 0.f; })
                    .case_(4u, [&] { back = bMin.z > 0.f; })
                    .case_(5u, [&] { back = bMax.z < 0.f; });
                culled = culled | back;
            };

            // 2. Six-plane frustum culling using Frustum::From(view) p-vertex test.
            $if((!culled) & ((params.Flags & kTitanCullFrustum) != 0u)) {
                $bool outside = false;
                for (uint32_t i = 0u; i < 6u; ++i) {
                    $float4 pl = make_float4(
                        params.FrustumPlanes[i * 4u + 0u],
                        params.FrustumPlanes[i * 4u + 1u],
                        params.FrustumPlanes[i * 4u + 2u],
                        params.FrustumPlanes[i * 4u + 3u]);
                    $float3 pv = make_float3(
                        select(bMin.x, bMax.x, pl.x >= 0.f),
                        select(bMin.y, bMax.y, pl.y >= 0.f),
                        select(bMin.z, bMax.z, pl.z >= 0.f));
                    outside = outside | ((dot(pl.xyz(), pv) + pl.w) < -0.001f);
                }
                culled = culled | outside;
            };

            // 3. Exact pixel-center subpixel culling with closed-interval + 1/256 snap tolerance.
            $if((!culled) & ((params.Flags & kTitanCullSubpixel) != 0u)) {
                $float4x4 proj = loadMat4(params.Projection);
                $float4x4 viewRot = loadMat4(params.ViewRotation);
                $float2 screenSz = make_float2(cast<float>(params.ScreenWidth), cast<float>(params.ScreenHeight));
                $bool allInFront = true;
                $float2 minPx = screenSz;
                $float2 maxPx = make_float2(0.f);
                for (uint32_t c = 0u; c < 8u; ++c) {
                    $float3 corner = make_float3(
                        (c & 1u) != 0u ? bMax.x : bMin.x,
                        (c & 2u) != 0u ? bMax.y : bMin.y,
                        (c & 4u) != 0u ? bMax.z : bMin.z);
                    $float4 clip = proj * (viewRot * make_float4(corner, 1.f));
                    allInFront = allInFront & (clip.w > 1e-4f) & (clip.z >= 0.f);
                    $float invW = 1.f / luisa::compute::max(abs(clip.w), 1e-4f);
                    $float2 px = clamp((clip.xy() * invW * 0.5f + 0.5f) * screenSz, make_float2(0.f), screenSz);
                    minPx = luisa::compute::min(minPx, px);
                    maxPx = luisa::compute::max(maxPx, px);
                }
                $if(allInFront) {
                    $bool zeroX = ceil((minPx.x - kSubpixelSnapEps) - 0.5f) > floor((maxPx.x + kSubpixelSnapEps) - 0.5f);
                    $bool zeroY = ceil((minPx.y - kSubpixelSnapEps) - 0.5f) > floor((maxPx.y + kSubpixelSnapEps) - 0.5f);
                    culled = culled | zeroX | zeroY;
                };
            };

            $if(!culled) {
                $bool deferToP2 = false;
                $if(((params.Flags & kTitanCullPrevHiZ) != 0u) & (params.HasPrevHiZ != 0u)) {
                    $float3 prevOff = make_float3(params.PrevCameraOffset[0], params.PrevCameraOffset[1], params.PrevCameraOffset[2]);
                    $float4x4 prevProj = loadMat4(params.PrevProjection);
                    $float4x4 prevViewRot = loadMat4(params.PrevViewRotation);
                    deferToP2 = TestBoxOccludedByHiZ(
                        bMin + prevOff, bMax + prevOff, prevProj, prevViewRot,
                        prevHiZ, params.PrevWidth, params.PrevHeight, params.PrevHiZMipCount);
                };
                $if(deferToP2) {
                    $uint qSlot = outCounts.atomic(2u).fetch_add(1u);
                    phase2Queue.write(qSlot, srcIdx);
                }
                $else {
                    EmitSurvivingCluster(
                        select(0u, 1u, isCutout), params.SolidCandidateCount, quadCount, cl,
                        outClusters, outIndirectWords, outCounts);
                };
            };
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanClusterCullP1Signature>(target, kernel, out, error);
}

bool CompileTitanClusterCullP2(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel1D kernel = [](const Var<TitanClusterCullP2Params>& params,
                         BindlessVar heap,
                         BufferVar<TitanClusterInstanceData> candidateClusters,
                         ImageVar<float> earlyHiZ,
                         BufferVar<uint32_t> p1Counts,
                         BufferVar<uint32_t> phase2Queue,
                         BufferVar<TitanClusterInstanceData> phase2OutClusters,
                         BufferVar<uint32_t> phase2IndirectWords,
                         BufferVar<uint32_t> phase2Counts) {
        set_block_size(64u);
        auto loadMat4 = MakeLoadMat4Callable();
        $uint tid = dispatch_id().x;
        $uint deferredCount = p1Counts.read(2u);
        $uint totalCandidates = params.SolidCandidateCount + params.CutoutCandidateCount;
        $if(tid < deferredCount) {
            $uint srcIdx = phase2Queue.read(tid);
            $if(srcIdx < totalCandidates) {
                $bool isCutout = srcIdx >= params.SolidCandidateCount;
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
                    cast<float>(cl.Origin[0] - params.CameraBlock[0]) - params.CameraFraction[0],
                    cast<float>(cl.Origin[1] - params.CameraBlock[1]) - params.CameraFraction[1],
                    cast<float>(cl.Origin[2] - params.CameraBlock[2]) - params.CameraFraction[2]);
                $float3 bMin = relOrigin + minLocal;
                $float3 bMax = relOrigin + maxLocal;

                $float4x4 proj = loadMat4(params.Projection);
                $float4x4 viewRot = loadMat4(params.ViewRotation);
                $bool stillOccluded = TestBoxOccludedByHiZ(
                    bMin, bMax, proj, viewRot,
                    earlyHiZ, params.ScreenWidth, params.ScreenHeight, params.HiZMipCount);
                $if(!stillOccluded) {
                    EmitSurvivingCluster(
                        select(0u, 1u, isCutout), params.SolidCandidateCount, quadCount, cl,
                        phase2OutClusters, phase2IndirectWords, phase2Counts);
                };
            };
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanClusterCullP2Signature>(target, kernel, out, error);
}

bool CompileTitanHiZMip0(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel2D kernel = [](const Var<TitanHiZMip0Params>& params,
                         ImageVar<float> mainDepth,
                         ImageVar<float> hiZMip0) {
        set_block_size(8u, 8u, 1u);
        $uint2 px = dispatch_id().xy();
        $if((px.x < params.Width) & (px.y < params.Height)) {
            $float d = mainDepth.read(px).x;
            hiZMip0.write(px, make_float4(d, 0.f, 0.f, 0.f));
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanHiZMip0Signature>(target, kernel, out, error);
}

bool CompileTitanHiZMip(const compiler::LuisaTargetConfig& target, compiler::LuisaCompiledArtifact& out, std::string& error) {
    Kernel2D kernel = [](const Var<TitanHiZMipParams>& params,
                         ImageVar<float> srcMip,
                         ImageVar<float> dstMip) {
        set_block_size(8u, 8u, 1u);
        $uint2 px = dispatch_id().xy();
        $if((px.x < params.DstWidth) & (px.y < params.DstHeight)) {
            $uint sx = px.x * 2u;
            $uint sy = px.y * 2u;
            $uint maxX = params.SrcWidth - 1u;
            $uint maxY = params.SrcHeight - 1u;
            $uint x0 = luisa::compute::min(sx, maxX);
            $uint x1 = luisa::compute::min(sx + 1u, maxX);
            $uint y0 = luisa::compute::min(sy, maxY);
            $uint y1 = luisa::compute::min(sy + 1u, maxY);
            $float d = luisa::compute::min(
                luisa::compute::min(srcMip.read(make_uint2(x0, y0)).x, srcMip.read(make_uint2(x1, y0)).x),
                luisa::compute::min(srcMip.read(make_uint2(x0, y1)).x, srcMip.read(make_uint2(x1, y1)).x));
            // Conservative odd-size reduction: every thread adds the 3rd column/row when the source extent is odd and > 1.
            $bool oddW = (params.SrcWidth > 1u) & ((params.SrcWidth & 1u) != 0u);
            $bool oddH = (params.SrcHeight > 1u) & ((params.SrcHeight & 1u) != 0u);
            $uint x2 = luisa::compute::min(sx + 2u, maxX);
            $uint y2 = luisa::compute::min(sy + 2u, maxY);
            $if(oddW) {
                d = luisa::compute::min(d, luisa::compute::min(
                    srcMip.read(make_uint2(x2, y0)).x,
                    srcMip.read(make_uint2(x2, y1)).x));
            };
            $if(oddH) {
                d = luisa::compute::min(d, luisa::compute::min(
                    srcMip.read(make_uint2(x0, y2)).x,
                    srcMip.read(make_uint2(x1, y2)).x));
            };
            $if(oddW & oddH) {
                d = luisa::compute::min(d, srcMip.read(make_uint2(x2, y2)).x);
            };
            dstMip.write(px, make_float4(d, 0.f, 0.f, 0.f));
        };
    };
    return compiler::CompileLuisaComputeKernel<TitanHiZMipSignature>(target, kernel, out, error);
}

}  // namespace

compiler::LuisaComputeShaderDesc<TitanClusterCullP1Signature> TitanClusterCullP1ShaderDesc() noexcept {
    return {"luciora:titan/cluster_cull_p1", &CompileTitanClusterCullP1};
}

compiler::LuisaComputeShaderDesc<TitanClusterCullP2Signature> TitanClusterCullP2ShaderDesc() noexcept {
    return {"luciora:titan/cluster_cull_p2", &CompileTitanClusterCullP2};
}

compiler::LuisaComputeShaderDesc<TitanHiZMip0Signature> TitanHiZMip0ShaderDesc() noexcept {
    return {"luciora:titan/hiz_mip0", &CompileTitanHiZMip0};
}

compiler::LuisaComputeShaderDesc<TitanHiZMipSignature> TitanHiZMipShaderDesc() noexcept {
    return {"luciora:titan/hiz_mip", &CompileTitanHiZMip};
}

}  // namespace luciora::shaders
