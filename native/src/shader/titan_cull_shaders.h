#pragma once

#include "compiler/luisa_compiler.h"
#include "shader/titan_pipeline_shaders.h"

#include <cstdint>

namespace luciora::shaders {

inline constexpr uint32_t kTitanCullFrustum = 1u << 0u;
inline constexpr uint32_t kTitanCullBackface = 1u << 1u;
inline constexpr uint32_t kTitanCullSubpixel = 1u << 2u;
inline constexpr uint32_t kTitanCullPrevHiZ = 1u << 3u;
inline constexpr uint32_t kTitanCullAllMain = kTitanCullFrustum | kTitanCullBackface | kTitanCullSubpixel;
inline constexpr uint32_t kTitanCullAllTwoPhase = kTitanCullAllMain | kTitanCullPrevHiZ;

inline constexpr uint32_t kTitanCullScatterIsPhase2 = 1u << 0u;
inline constexpr uint32_t kTitanCullScatterZeroTailIndirect = 1u << 1u;

struct alignas(16) TitanCullUint4 {
    uint32_t X;
    uint32_t Y;
    uint32_t Z;
    uint32_t W;
};
static_assert(sizeof(TitanCullUint4) == 16);

struct alignas(16) TitanClusterCullParams {
    float Projection[16];
    float ViewRotation[16];
    float PrevProjection[16];
    float PrevViewRotation[16];
    float FrustumPlanes[24];  // 6 planes * (nx, ny, nz, d) in camera-relative world space
    int32_t CameraBlock[3];
    uint32_t SolidCandidateCount;
    float CameraFraction[3];
    uint32_t CutoutCandidateCount;
    float PrevCameraOffset[3];  // currCam - prevCam computed in double precision on CPU
    uint32_t HasPrevHiZ;
    uint32_t ScreenWidth;
    uint32_t ScreenHeight;
    uint32_t PrevWidth;
    uint32_t PrevHeight;
    uint32_t PrevHiZMipCount;
    uint32_t Flags;  // kTitanCull* bitmask
    uint32_t GridGroupsX;
    uint32_t Pad0;
    float BackfaceEyeOffset[3];  // Effective optical center in camera-relative world space
    uint32_t Pad1;
};
static_assert(sizeof(TitanClusterCullParams) == 448);

struct alignas(16) TitanClusterCullP2Params {
    float Projection[16];
    float ViewRotation[16];
    int32_t CameraBlock[3];
    uint32_t SolidCandidateCount;
    float CameraFraction[3];
    uint32_t CutoutCandidateCount;
    uint32_t ScreenWidth;
    uint32_t ScreenHeight;
    uint32_t HiZMipCount;
    uint32_t Flags;
    uint32_t GridGroupsX;
    uint32_t Pad[3];
};
static_assert(sizeof(TitanClusterCullP2Params) == 192);

struct alignas(16) TitanCullScanParams {
    uint32_t Count;
    uint32_t GridGroupsX;
    uint32_t WriteTotalCounts;
    uint32_t Pad;
};
static_assert(sizeof(TitanCullScanParams) == 16);

struct alignas(16) TitanCullScatterParams {
    uint32_t TotalItems;
    uint32_t SolidCandidateCount;
    uint32_t GridGroupsX;
    uint32_t Flags;  // kTitanCullScatter*
};
static_assert(sizeof(TitanCullScatterParams) == 16);

struct alignas(16) TitanHiZMip0Params {
    uint32_t Width;
    uint32_t Height;
    uint32_t Pad[2];
};
static_assert(sizeof(TitanHiZMip0Params) == 16);

struct alignas(16) TitanHiZMipParams {
    uint32_t SrcWidth;
    uint32_t SrcHeight;
    uint32_t DstWidth;
    uint32_t DstHeight;
};
static_assert(sizeof(TitanHiZMipParams) == 16);

using TitanClusterCullP1Signature = compiler::LuisaComputeSignature<
    TitanClusterCullParams,
    compiler::LuisaBindlessArrayTag,                     // Bindless terrain pages
    compiler::LuisaBufferTag<TitanClusterInstanceData>,  // CandidateClusters
    compiler::LuisaImage2DTag<float>,                    // PrevHiZ (or 1x1 dummy when HasPrevHiZ == 0)
    compiler::LuisaRWBufferTag<uint32_t>,                // OutDecisionBuf (packed outcome | quadCount | localExcl)
    compiler::LuisaRWBufferTag<TitanCullUint4>>;         // OutBlockSums ({solid, cutout, defer, 0} per 64-item group)

using TitanClusterCullP2Signature = compiler::LuisaComputeSignature<
    TitanClusterCullP2Params,
    compiler::LuisaBindlessArrayTag,                     // Bindless terrain pages
    compiler::LuisaBufferTag<TitanClusterInstanceData>,  // CandidateClusters
    compiler::LuisaImage2DTag<float>,                    // EarlyHiZ (current frame Phase 1)
    compiler::LuisaBufferTag<uint32_t>,                  // P1Counts ([2]=phase2Deferred)
    compiler::LuisaBufferTag<uint32_t>,                  // Phase2Queue (original srcIdx entries)
    compiler::LuisaRWBufferTag<uint32_t>,                // OutDecisionBuf
    compiler::LuisaRWBufferTag<TitanCullUint4>>;         // OutBlockSums

using TitanCullScanBlocksSignature = compiler::LuisaComputeSignature<
    TitanCullScanParams,
    compiler::LuisaBufferTag<TitanCullUint4>,    // InValues
    compiler::LuisaRWBufferTag<TitanCullUint4>,  // OutExcl
    compiler::LuisaRWBufferTag<TitanCullUint4>,  // OutSuperSums (dummy when WriteTotalCounts != 0)
    compiler::LuisaRWBufferTag<uint32_t>>;       // OutCounts ([0]=solid, [1]=cutout, [2]=defer, [3]=0)

using TitanCullScanAddSignature = compiler::LuisaComputeSignature<
    TitanCullScanParams,
    compiler::LuisaBufferTag<TitanCullUint4>,    // ParentExcl
    compiler::LuisaRWBufferTag<TitanCullUint4>>;  // InOutChildExcl

using TitanClusterCullScatterSignature = compiler::LuisaComputeSignature<
    TitanCullScatterParams,
    compiler::LuisaBufferTag<TitanClusterInstanceData>,    // CandidateClusters
    compiler::LuisaBufferTag<uint32_t>,                    // DecisionBuf
    compiler::LuisaBufferTag<TitanCullUint4>,              // BlockExcl
    compiler::LuisaBufferTag<uint32_t>,                    // InCounts ([0]=solid, [1]=cutout)
    compiler::LuisaBufferTag<uint32_t>,                    // InPhase2Queue (dummy in Phase 1)
    compiler::LuisaRWBufferTag<TitanClusterInstanceData>,  // OutClusters
    compiler::LuisaRWBufferTag<uint32_t>,                  // OutIndirectWords (5 uints per slot)
    compiler::LuisaRWBufferTag<uint32_t>>;                 // OutPhase2Queue (dummy in Phase 2)

using TitanHiZMip0Signature = compiler::LuisaComputeSignature<
    TitanHiZMip0Params,
    compiler::LuisaImage2DTag<float>,     // MainDepth (depth aspect SRV)
    compiler::LuisaRWImage2DTag<float>>;  // HiZPyramid mip 0 (R32_FLOAT UAV)

using TitanHiZMipSignature = compiler::LuisaComputeSignature<
    TitanHiZMipParams,
    compiler::LuisaImage2DTag<float>,     // HiZPyramid mip m - 1 (R32_FLOAT SRV)
    compiler::LuisaRWImage2DTag<float>>;  // HiZPyramid mip m (R32_FLOAT UAV)

using TitanVisBufferMergeP2Signature = compiler::LuisaComputeSignature<
    TitanHiZMip0Params,
    compiler::LuisaImage2DTag<uint32_t>,     // VisP1 (R32_UINT SRV)
    compiler::LuisaImage2DTag<uint32_t>,     // VisP2 (R32_UINT SRV)
    compiler::LuisaImage2DTag<float>,        // EarlyHiZ mip 0 (R32_FLOAT SRV, P1 depth snapshot)
    compiler::LuisaImage2DTag<float>,        // MainDepth (depth aspect SRV, final max(P1, P2) depth)
    compiler::LuisaRWImage2DTag<uint32_t>>;  // OutVisBuffer (R32_UINT UAV)

[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanClusterCullP1Signature> TitanClusterCullP1ShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanClusterCullP2Signature> TitanClusterCullP2ShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanCullScanBlocksSignature> TitanCullScanBlocksShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanCullScanAddSignature> TitanCullScanAddShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanClusterCullScatterSignature> TitanClusterCullScatterShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanHiZMip0Signature> TitanHiZMip0ShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanHiZMipSignature> TitanHiZMipShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanVisBufferMergeP2Signature> TitanVisBufferMergeP2ShaderDesc() noexcept;

}  // namespace luciora::shaders
