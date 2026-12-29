#pragma once

#include "compiler/luisa_compiler.h"
#include "shader/titan_pipeline_shaders.h"

#include <cstdint>

namespace luciora::shaders {

inline constexpr uint32_t kTitanVsmMaxCascades = 4u;
inline constexpr uint32_t kTitanVsmMinCascades = 2u;
inline constexpr uint32_t kTitanVsmGridDim = 16u;
inline constexpr uint32_t kTitanVsmPagesPerCascade = 256u;
inline constexpr uint32_t kTitanVsmMaxVirtualPages = 1024u;
inline constexpr uint32_t kTitanVsmDirtyBitsetWords = 32u;
inline constexpr uint32_t kTitanVsmPageTexels = 128u;
inline constexpr uint32_t kTitanVsmMaxDynamicPages = 256u;
inline constexpr uint32_t kTitanVsmDynAtlasPagesX = 16u;
inline constexpr uint32_t kTitanVsmDynAtlasDim = 2048u;
inline constexpr float kTitanVsmZHalfExtent = 384.0f;
inline constexpr float kTitanVsmZSnapStep = 64.0f;

// Dual-cascade toroidal 2D terrain height clipmap (Level 0: 1 m/cell, Level 1: 2 m/cell).
inline constexpr uint32_t kTitanHmapGridDim = 512u;
inline constexpr uint32_t kTitanHmapLevels = 2u;
inline constexpr uint32_t kTitanHmapCellsPerLevel = kTitanHmapGridDim * kTitanHmapGridDim;
inline constexpr uint32_t kTitanHmapTotalCells = kTitanHmapLevels * kTitanHmapCellsPerLevel;
inline constexpr uint32_t kTitanHmapAtlasWidth = kTitanHmapGridDim * kTitanHmapLevels;
inline constexpr uint32_t kTitanHmapAtlasHeight = kTitanHmapGridDim;
inline constexpr uint32_t kTitanHmapDirtyBitsetWords = kTitanHmapTotalCells / 32u;
inline constexpr float kTitanHmapEmptyHeight = -16384.0f;
inline constexpr float kTitanHmapHeightBias = 2048.0f;
inline constexpr float kTitanHmapHeightScale = 256.0f;
inline constexpr float kTitanHmapHeightInvScale = 1.0f / kTitanHmapHeightScale;

// PageTable uint32_t bit layout.
inline constexpr uint32_t kTitanVsmPageResidentClean = 1u << 0u;
inline constexpr uint32_t kTitanVsmPageDirty = 1u << 1u;
inline constexpr uint32_t kTitanVsmPageStaticShift = 2u;
inline constexpr uint32_t kTitanVsmPageStaticMask = 0x3FFu;
inline constexpr uint32_t kTitanVsmPageDynamicShift = 12u;
inline constexpr uint32_t kTitanVsmPageDynamicMask = 0x1FFu;
inline constexpr uint32_t kTitanVsmPageHasStatic = 1u << 21u;
inline constexpr uint32_t kTitanVsmPageHasCutout = 1u << 22u;

// TitanVsmParams::FullInvalidate bit flags.
inline constexpr uint32_t kTitanVsmInvalidateFull = 1u << 0u;
inline constexpr uint32_t kTitanVsmInvalidateCutout = 1u << 1u;

// PageRequestFlags uint32_t bit layout.
inline constexpr uint32_t kTitanVsmReqPrimaryStatic = 1u << 0u;
inline constexpr uint32_t kTitanVsmReqDynamic = 1u << 1u;
inline constexpr uint32_t kTitanVsmReqHaloStatic = 1u << 2u;

struct alignas(16) TitanVsmUint4 {
    uint32_t X;
    uint32_t Y;
    uint32_t Z;
    uint32_t W;
};
static_assert(sizeof(TitanVsmUint4) == 16);

struct alignas(16) TitanVsmLightBox {
    float MinX;
    float MinY;
    float MinZ;
    float Pad0;
    float MaxX;
    float MaxY;
    float MaxZ;
    float Pad1;
};
static_assert(sizeof(TitanVsmLightBox) == 32);

struct alignas(16) TitanVsmDrawInstance {
    int32_t Origin[3];
    uint32_t HotTexelOffset;
    uint32_t DictTexelOffset;
    uint32_t PageSlot;
    uint32_t PackedPage;  // bits 0..1: cascade, bits 2..11: staticPhysSlot, bit 12: cutout, bit 13: extendedColor
    uint32_t QuadCount;
    int32_t WorldPageX;
    int32_t WorldPageY;
    uint32_t Pad[2];
};
static_assert(sizeof(TitanVsmDrawInstance) == 48);

struct alignas(16) TitanVsmParams {
    float InvProj[16];
    float InvViewRot[16];
    float LightRight[4];
    float LightUp[4];
    float LightForward[4];  // Travel direction from light toward scene (-L).
    int32_t AnchorBlock[3];
    uint32_t CascadeCount;
    float CameraRel[3];  // camera_block - anchor_block + camera_fraction
    uint32_t ScreenWidth;
    uint32_t ScreenHeight;
    uint32_t StaticAtlasDim;
    uint32_t StaticPagesPerAxis;
    uint32_t StaticPhysPageCount;
    uint32_t FullInvalidate;
    uint32_t DirtyBoxCount;
    uint32_t FrameIndex;
    uint32_t SolidCandidateCount;
    uint32_t CutoutCandidateCount;
    uint32_t SolidDrawCap;
    uint32_t CutoutDrawCap;
    float InvZSpan;
    float ZHalfExtent;
    uint32_t DynamicAtlasDim;
    uint32_t DynamicPagesPerAxis;
    uint32_t Active;
    int32_t CascadeOriginSnap[16];  // 4 ints per cascade: pageOriginX, pageOriginY, zSnapStep, 0
    float CascadeBounds[16];        // 4 floats per cascade: pageSize, invPageSize, radius, zOrigin
};
static_assert(sizeof(TitanVsmParams) == 400);

struct alignas(16) TitanVsmClampParams {
    uint32_t Index0;
    uint32_t Cap0;
    uint32_t Index1;
    uint32_t Cap1;
};
static_assert(sizeof(TitanVsmClampParams) == 16);

struct alignas(16) TitanVsmCullBatchParams {
    uint32_t ClusterOffset;
    uint32_t ClusterCount;
    uint32_t SolidDrawCap;
    uint32_t CutoutDrawCap;
};
static_assert(sizeof(TitanVsmCullBatchParams) == 16);

struct alignas(16) TitanVsmZeroIndirectParams {
    uint32_t SolidDrawCap;
    uint32_t CutoutDrawCap;
    uint32_t Unconditional;
    uint32_t Pad;
};
static_assert(sizeof(TitanVsmZeroIndirectParams) == 16);

struct alignas(16) TitanVsmDynamicBatchParams {
    uint32_t InstanceCount;
    uint32_t MaxDynPairs;
    uint32_t IndexCount;
    float AlphaCutoff;
};
static_assert(sizeof(TitanVsmDynamicBatchParams) == 16);

struct alignas(16) TitanVsmProbeParams {
    uint32_t PointCount;
    float Bias;
    uint32_t Pad[2];
};
static_assert(sizeof(TitanVsmProbeParams) == 16);

struct alignas(16) TitanVsmProbePoint {
    float X;
    float Y;
    float Z;
    float Pad;
};
static_assert(sizeof(TitanVsmProbePoint) == 16);

struct alignas(16) TitanHmapParams {
    int32_t OriginCell[4];   // L0_X, L0_Z, L1_X, L1_Z (world integer cell coordinates)
    int32_t AnchorBlock[4];  // AnchorX (even), AnchorY, AnchorZ (even), 0
    uint32_t SolidCandidateCount;
    uint32_t CutoutCandidateCount;
    uint32_t FullRebuild;
    uint32_t BatchClusterOffset;
    uint32_t BatchClusterCount;
    uint32_t Pad[3];
};
static_assert(sizeof(TitanHmapParams) == 64);

struct alignas(16) TitanShadowResolveParams {
    float Proj[16];
    float LightDirCam[3];
    uint32_t EnableVsm;
    uint32_t EnablePcss;
    uint32_t EnableContactShadows;
    uint32_t EnableHorizonShadows;
    float VsmOuterRadius;
    int32_t HmapOriginCell[4];   // L0_X, L0_Z, L1_X, L1_Z
    int32_t HmapAnchorBlock[4];  // AnchorX (even), AnchorY, AnchorZ (even), Flags (bit 0: HasStatic360)
    float HmapCameraRel[4];      // xyz: camera_block - hmap_anchor_block + camera_fraction; w: raw lightDir.y (-2 if unset)
};
static_assert(sizeof(TitanShadowResolveParams) == 144);

using TitanVsmInvalidateSignature = compiler::LuisaComputeSignature<
    TitanVsmParams,
    compiler::LuisaBufferTag<TitanVsmLightBox>,  // DirtyBoxes (1 dummy element when DirtyBoxCount == 0)
    compiler::LuisaRWBufferTag<uint32_t>,        // PageTable[1024]
    compiler::LuisaRWBufferTag<TitanVsmUint4>,   // PageMeta[1024]
    compiler::LuisaRWBufferTag<TitanVsmUint4>,   // PhysMeta[1024]
    compiler::LuisaRWBufferTag<uint32_t>,        // PageRequestFlags[1024]
    compiler::LuisaRWBufferTag<uint32_t>>;       // DirtyPageBitset[32]

using TitanVsmMarkPagesSignature = compiler::LuisaComputeSignature<
    TitanVsmParams,
    compiler::LuisaImage2DTag<float>,       // MainDepth (depth aspect SRV)
    compiler::LuisaRWBufferTag<uint32_t>>;  // PageRequestFlags[1024]

using TitanVsmMarkRigidSignature = compiler::LuisaComputeSignature<
    TitanVsmParams,
    TitanVsmDynamicBatchParams,
    compiler::LuisaByteBufferTag,           // luciora_rigid_instance_desc[]
    compiler::LuisaRWBufferTag<uint32_t>>;  // PageRequestFlags[1024]

using TitanVsmAllocSignature = compiler::LuisaComputeSignature<
    TitanVsmParams,
    compiler::LuisaBufferTag<uint32_t>,         // PageRequestFlags[1024]
    compiler::LuisaRWBufferTag<uint32_t>,       // PageTable[1024]
    compiler::LuisaRWBufferTag<TitanVsmUint4>,  // PhysMeta[1024]
    compiler::LuisaRWBufferTag<uint32_t>,       // DirtyPageBitset[32]
    compiler::LuisaRWBufferTag<uint32_t>,       // DirtyStaticPages[1024]
    compiler::LuisaRWBufferTag<uint32_t>,       // ActiveDynamicPages[256]
    compiler::LuisaRWBufferTag<uint32_t>,       // ClearStaticIndirectArgs[5]
    compiler::LuisaRWBufferTag<uint32_t>>;      // VsmStats[4]: req, hit, dirty, dyn

using TitanVsmClearSignature = compiler::LuisaRasterSignature<
    TitanVsmParams,
    compiler::LuisaBufferTag<uint32_t>>;  // DirtyStaticPages[1024]

using TitanVsmCull360Signature = compiler::LuisaComputeSignature<
    TitanVsmParams,
    TitanVsmCullBatchParams,
    compiler::LuisaBindlessArrayTag,                     // Bindless terrain pages
    compiler::LuisaBufferTag<TitanClusterInstanceData>,  // 360 candidate cluster sub-slice
    compiler::LuisaRWBufferTag<uint32_t>,                // PageTable[1024]
    compiler::LuisaBufferTag<uint32_t>,                  // DirtyPageBitset[32]
    compiler::LuisaBufferTag<uint32_t>,                  // VsmStats[4]
    compiler::LuisaRWBufferTag<TitanVsmDrawInstance>,    // OutDraws
    compiler::LuisaRWBufferTag<uint32_t>,                // OutIndirectWords (5 uints per draw)
    compiler::LuisaRWBufferTag<uint32_t>>;               // OutCounts ([0]=solid, [1]=cutout, [2..3]=reserved)

using TitanVsmStaticSolidSignature = compiler::LuisaRasterSignature<
    TitanVsmParams,
    compiler::LuisaBindlessArrayTag>;

using TitanVsmStaticCutoutSignature = compiler::LuisaRasterSignature<
    TitanVsmParams,
    compiler::LuisaBindlessArrayTag,
    TitanVisCutoutPixelParams,
    compiler::LuisaImage2DTag<float>>;

using TitanVsmCullDynamicSignature = compiler::LuisaComputeSignature<
    TitanVsmParams,
    TitanVsmDynamicBatchParams,
    compiler::LuisaByteBufferTag,               // luciora_rigid_instance_desc[]
    compiler::LuisaBufferTag<uint32_t>,         // ActiveDynamicPages[256]
    compiler::LuisaBufferTag<uint32_t>,         // VsmStats[4]
    compiler::LuisaRWBufferTag<TitanVsmUint4>,  // DynPairs
    compiler::LuisaRWBufferTag<uint32_t>>;      // DynIndirectArgs[5]

using TitanVsmDynamicSolidSignature = compiler::LuisaRasterSignature<
    TitanVsmParams,
    TitanVsmDynamicBatchParams,
    compiler::LuisaByteBufferTag,              // luciora_rigid_instance_desc[]
    compiler::LuisaBufferTag<TitanVsmUint4>>;  // DynPairs

using TitanVsmDynamicCutoutSignature = compiler::LuisaRasterSignature<
    TitanVsmParams,
    TitanVsmDynamicBatchParams,
    compiler::LuisaByteBufferTag,             // luciora_rigid_instance_desc[]
    compiler::LuisaBufferTag<TitanVsmUint4>,  // DynPairs
    TitanVsmDynamicBatchParams,
    compiler::LuisaImage2DTag<float>>;  // Albedo texture

using TitanVsmClampUintSignature = compiler::LuisaComputeSignature<
    TitanVsmClampParams,
    compiler::LuisaRWBufferTag<uint32_t>>;

using TitanVsmZeroIndirectSignature = compiler::LuisaComputeSignature<
    TitanVsmZeroIndirectParams,
    compiler::LuisaBufferTag<uint32_t>,     // VsmStats[4]
    compiler::LuisaBufferTag<uint32_t>,     // OutCounts[4]
    compiler::LuisaRWBufferTag<uint32_t>>;  // OutIndirectWords

using TitanVsmProbeSignature = compiler::LuisaComputeSignature<
    TitanVsmParams,
    TitanVsmProbeParams,
    compiler::LuisaBufferTag<TitanVsmProbePoint>,
    compiler::LuisaBufferTag<uint32_t>,  // PageTable[1024]
    compiler::LuisaImage2DTag<float>,    // StaticAtlas
    compiler::LuisaImage2DTag<float>,    // DynamicAtlas
    compiler::LuisaRWBufferTag<float>>;  // OutVisibility (1=lit, 0=shadow, -1=unmapped)

using TitanHmapClearSignature = compiler::LuisaComputeSignature<
    TitanHmapParams,
    compiler::LuisaBufferTag<uint32_t>,     // DirtyCellBitset[16384]
    compiler::LuisaRWBufferTag<uint32_t>>;  // AccumHeights[2 * 512 * 512 * 2]

using TitanHmapSplatSignature = compiler::LuisaComputeSignature<
    TitanHmapParams,
    compiler::LuisaBindlessArrayTag,                     // Bindless terrain pages
    compiler::LuisaBufferTag<TitanClusterInstanceData>,  // 360 candidate clusters (solid then cutout)
    compiler::LuisaBufferTag<uint32_t>,                  // DirtyCellBitset[16384]
    compiler::LuisaRWBufferTag<uint32_t>>;               // AccumHeights[2 * 512 * 512 * 2]

using TitanHmapResolveSignature = compiler::LuisaComputeSignature<
    TitanHmapParams,
    compiler::LuisaBufferTag<uint32_t>,   // DirtyCellBitset[16384]
    compiler::LuisaBufferTag<uint32_t>,   // AccumHeights[2 * 512 * 512 * 2]
    compiler::LuisaRWImage2DTag<float>>;  // HeightClipmap (1024x512 RG16_FLOAT)

using TitanShadowResolveSignature = compiler::LuisaComputeSignature<
    TitanVsmParams,
    TitanShadowResolveParams,
    compiler::LuisaImage2DTag<uint32_t>,  // GBufferB (oct8 geometric normal in .z)
    compiler::LuisaImage2DTag<uint32_t>,  // GBufferC (surface flags in .y bits 4..7)
    compiler::LuisaImage2DTag<float>,     // MainDepth (depth aspect SRV)
    compiler::LuisaImage2DTag<uint32_t>,  // TileMaterialMask
    compiler::LuisaBufferTag<uint32_t>,   // PageTable[1024]
    compiler::LuisaImage2DTag<float>,     // StaticAtlas (depth aspect SRV)
    compiler::LuisaImage2DTag<float>,     // DynamicAtlas (depth aspect SRV)
    compiler::LuisaImage2DTag<float>,     // HeightClipmap (1024x512 RG16_FLOAT or 1x1 sentinel)
    compiler::LuisaRWImage2DTag<float>>;  // DirectShadowMask (RG8_UNORM: .x=combined, .y=contact)

[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanVsmInvalidateSignature> TitanVsmInvalidateShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanVsmMarkPagesSignature> TitanVsmMarkPagesShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanVsmMarkRigidSignature> TitanVsmMarkRigidShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanVsmAllocSignature> TitanVsmAllocShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TitanVsmClearSignature> TitanVsmClearShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanVsmCull360Signature> TitanVsmCull360ShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TitanVsmStaticSolidSignature> TitanVsmStaticSolidShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TitanVsmStaticCutoutSignature> TitanVsmStaticCutoutShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanVsmCullDynamicSignature> TitanVsmCullDynamicShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TitanVsmDynamicSolidSignature> TitanVsmDynamicSolidShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TitanVsmDynamicCutoutSignature> TitanVsmDynamicCutoutShaderDesc(bool linear = false) noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanVsmClampUintSignature> TitanVsmClampUintShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanVsmZeroIndirectSignature> TitanVsmZeroIndirectShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanVsmProbeSignature> TitanVsmProbeShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanHmapClearSignature> TitanHmapClearShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanHmapSplatSignature> TitanHmapSplatShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanHmapResolveSignature> TitanHmapResolveShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaComputeShaderDesc<TitanShadowResolveSignature> TitanShadowResolveShaderDesc() noexcept;

}  // namespace luciora::shaders
