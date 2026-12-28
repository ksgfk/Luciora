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
    uint32_t Pad[2];
};
static_assert(sizeof(TitanClusterCullParams) == 432);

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
};
static_assert(sizeof(TitanClusterCullP2Params) == 176);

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
    compiler::LuisaRWBufferTag<TitanClusterInstanceData>,  // OutClusters (Phase 1)
    compiler::LuisaRWBufferTag<uint32_t>,                // OutIndirectWords (5 uints per slot)
    compiler::LuisaRWBufferTag<uint32_t>,                // OutCounts ([0]=solid, [1]=cutout, [2]=phase2Deferred, [3]=reserved)
    compiler::LuisaRWBufferTag<uint32_t>>;               // Phase2Queue (original srcIdx entries)

using TitanClusterCullP2Signature = compiler::LuisaComputeSignature<
    TitanClusterCullP2Params,
    compiler::LuisaBindlessArrayTag,                     // Bindless terrain pages
    compiler::LuisaBufferTag<TitanClusterInstanceData>,  // CandidateClusters
    compiler::LuisaImage2DTag<float>,                    // EarlyHiZ (current frame Phase 1)
    compiler::LuisaBufferTag<uint32_t>,                  // P1Counts ([2]=phase2Deferred)
    compiler::LuisaBufferTag<uint32_t>,                  // Phase2Queue (original srcIdx entries)
    compiler::LuisaRWBufferTag<TitanClusterInstanceData>,  // Phase2OutClusters
    compiler::LuisaRWBufferTag<uint32_t>,                // Phase2IndirectWords (5 uints per slot)
    compiler::LuisaRWBufferTag<uint32_t>>;               // Phase2Counts ([0]=solid, [1]=cutout, [2..3]=reserved)

using TitanHiZMip0Signature = compiler::LuisaComputeSignature<
    TitanHiZMip0Params,
    compiler::LuisaImage2DTag<float>,     // MainDepth (depth aspect SRV)
    compiler::LuisaRWImage2DTag<float>>;  // HiZPyramid mip 0 (R32_FLOAT UAV)

using TitanHiZMipSignature = compiler::LuisaComputeSignature<
    TitanHiZMipParams,
    compiler::LuisaImage2DTag<float>,     // HiZPyramid mip m - 1 (R32_FLOAT SRV)
    compiler::LuisaRWImage2DTag<float>>;  // HiZPyramid mip m (R32_FLOAT UAV)

[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanClusterCullP1Signature> TitanClusterCullP1ShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanClusterCullP2Signature> TitanClusterCullP2ShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanHiZMip0Signature> TitanHiZMip0ShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanHiZMipSignature> TitanHiZMipShaderDesc() noexcept;

}  // namespace luciora::shaders
