#pragma once

#include "compiler/luisa_compiler.h"

#include <cstdint>

namespace luciora::shaders {

inline constexpr uint32_t kTitanCortaoLutWidth = 24u;
inline constexpr uint32_t kTitanCortaoLutHeight = 24u;
inline constexpr uint32_t kTitanCortaoLutSlices = 16u;
inline constexpr uint32_t kTitanCortaoMaxMips = 6u;
inline constexpr uint32_t kTitanCortaoMaxHistoryFrames = 12u;

struct alignas(16) TitanCortaoPrepassParams {
    float InvProj[16];
    float InvViewRot[16];
    uint32_t ScreenWidth;
    uint32_t ScreenHeight;
    uint32_t FrameIndex;
    uint32_t Pad;
};
static_assert(sizeof(TitanCortaoPrepassParams) == 144);

struct alignas(16) TitanCortaoMipParams {
    float InvProj[16];
    uint32_t SrcWidth;
    uint32_t SrcHeight;
    uint32_t DstWidth;
    uint32_t DstHeight;
    uint32_t MipLevel;
    uint32_t Pad[3];
};
static_assert(sizeof(TitanCortaoMipParams) == 96);

struct alignas(16) TitanCortaoMainParams {
    float Proj[16];
    float InvProj[16];
    float InvViewRot[16];
    uint32_t ScreenWidth;
    uint32_t ScreenHeight;
    uint32_t FrameIndex;
    uint32_t MaxMipLevel;
    float RadiusM;
    float Pad[3];
};
static_assert(sizeof(TitanCortaoMainParams) == 224);

struct alignas(16) TitanCortaoFilterParams {
    uint32_t ScreenWidth;
    uint32_t ScreenHeight;
    uint32_t Pad[2];
};
static_assert(sizeof(TitanCortaoFilterParams) == 16);

struct alignas(16) TitanCortaoTemporalParams {
    float InvProj[16];
    float PrevInvProj[16];
    float InvViewRot[16];
    float PrevViewRot[16];
    float PrevCameraDelta[4];
    float JitterUvDelta[2];
    float RadiusM;
    uint32_t ScreenWidth;
    uint32_t ScreenHeight;
    uint32_t HasTemporalHistory;
    uint32_t Pad[2];
};
static_assert(sizeof(TitanCortaoTemporalParams) == 304);

using TitanCortaoLutSignature = compiler::LuisaComputeSignature<
    compiler::LuisaRWVolume3DTag<uint32_t>>;  // OccluderLut (24x24x16 R32_UINT)

using TitanCortaoPrepassSignature = compiler::LuisaComputeSignature<
    TitanCortaoPrepassParams,
    compiler::LuisaImage2DTag<uint32_t>,     // GBufferB
    compiler::LuisaImage2DTag<uint32_t>,     // GBufferC
    compiler::LuisaImage2DTag<float>,        // MainDepth
    compiler::LuisaRWImage2DTag<uint32_t>>;  // PackedData mip 0 (R32_UINT)

using TitanCortaoMipSignature = compiler::LuisaComputeSignature<
    TitanCortaoMipParams,
    compiler::LuisaImage2DTag<uint32_t>,     // SrcMip (R32_UINT)
    compiler::LuisaRWImage2DTag<uint32_t>>;  // DstMip (R32_UINT)

using TitanCortaoMainSignature = compiler::LuisaComputeSignature<
    TitanCortaoMainParams,
    compiler::LuisaImage2DTag<uint32_t>,   // PackedMip0
    compiler::LuisaImage2DTag<uint32_t>,   // PackedMip1
    compiler::LuisaImage2DTag<uint32_t>,   // PackedMip2
    compiler::LuisaImage2DTag<uint32_t>,   // PackedMip3
    compiler::LuisaImage2DTag<uint32_t>,   // PackedMip4
    compiler::LuisaImage2DTag<uint32_t>,   // PackedMip5
    compiler::LuisaImage2DTag<uint32_t>,   // GBufferB
    compiler::LuisaImage2DTag<uint32_t>,   // GBufferC
    compiler::LuisaImage2DTag<float>,      // MainDepth
    compiler::LuisaVolume3DTag<uint32_t>,  // OccluderLut (24x24x16 R32_UINT)
    compiler::LuisaRWImage2DTag<float>>;   // CortaoRaw (RGBA8_UNORM)

using TitanCortaoFilterSignature = compiler::LuisaComputeSignature<
    TitanCortaoFilterParams,
    compiler::LuisaImage2DTag<uint32_t>,  // PackedMip0
    compiler::LuisaImage2DTag<float>,     // CortaoRaw
    compiler::LuisaRWImage2DTag<float>>;  // CortaoFiltered (RGBA8_UNORM)

using TitanCortaoTemporalSignature = compiler::LuisaComputeSignature<
    TitanCortaoTemporalParams,
    compiler::LuisaImage2DTag<float>,        // CortaoFiltered
    compiler::LuisaImage2DTag<uint32_t>,     // PackedMip0
    compiler::LuisaImage2DTag<float>,        // VelocityBuffer
    compiler::LuisaImage2DTag<float>,        // PrevAoHistory
    compiler::LuisaImage2DTag<uint32_t>,     // PrevDepthHistory
    compiler::LuisaRWImage2DTag<float>,      // CurrAoHistory
    compiler::LuisaRWImage2DTag<uint32_t>>;  // CurrDepthHistory

[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanCortaoLutSignature> TitanCortaoLutShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanCortaoPrepassSignature> TitanCortaoPrepassShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanCortaoMipSignature> TitanCortaoMipShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanCortaoMainSignature> TitanCortaoMainShaderDesc(uint32_t sampleCount = 12u) noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanCortaoFilterSignature> TitanCortaoFilterShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanCortaoTemporalSignature> TitanCortaoTemporalShaderDesc() noexcept;

}  // namespace luciora::shaders
