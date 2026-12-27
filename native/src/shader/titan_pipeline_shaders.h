#pragma once

#include "shader/luisa_compiler.h"

#include <cstdint>

namespace luciora::compiler {

inline constexpr uint32_t kTitanSurfaceValid = 1u << 0u;
inline constexpr uint32_t kTitanSurfaceMetallic = 1u << 1u;
inline constexpr uint32_t kTitanSurfaceSubsurface = 1u << 2u;
inline constexpr uint32_t kTitanSurfaceFoliage = 1u << 3u;

inline constexpr uint32_t kTitanTileSky = 1u << 0u;
inline constexpr uint32_t kTitanTilePrelit0A = 1u << 1u;
inline constexpr uint32_t kTitanTileStandardPbr = 1u << 2u;
inline constexpr uint32_t kTitanTileMetallic = 1u << 3u;
inline constexpr uint32_t kTitanTileFoliageSss = 1u << 4u;
inline constexpr uint32_t kTitanTileEmissive = 1u << 5u;

struct alignas(16) TitanClusterInstanceData {
    int32_t Origin[3];
    uint32_t ClusterIdPlusOne;
    uint32_t HotTexelOffset;
    uint32_t ColdTexelOffset;
    uint32_t DictTexelOffset;
    uint32_t PageSlot;
    float Visibility;
    uint32_t Flags;  // bits 0..15: quadCount, bit 16: cutout, bit 17: extendedColor, bits 24..29: bucketNormalCone
    uint32_t Pad[6];
};
static_assert(sizeof(TitanClusterInstanceData) == 64);

struct alignas(16) TitanVisBufferParams {
    float Projection[16];
    float Rotation[16];
    int32_t Camera[3];
    uint32_t ExtendedColor;
    float Fraction[3];
    uint32_t UseRgss;
    float PixelSize[2];
    float Cutoff;
    uint32_t Pad;
};
static_assert(sizeof(TitanVisBufferParams) == 176);

struct alignas(16) TitanVisResolveParams {
    float Projection[16];
    float ViewRotation[16];
    float UnjitteredProjection[16];
    float PrevUnjitteredProjection[16];
    float PrevViewRotation[16];
    int32_t CameraBlock[3];
    uint32_t ScreenWidth;
    float CameraFraction[3];
    uint32_t ScreenHeight;
    float PrevCameraDelta[3];
    uint32_t HasTemporalHistory;
    float AtlasPixelSize[2];
    uint32_t MaterialCount;
    uint32_t CompanionFlags;  // bit 0: hasNormalAtlas, bit 1: hasSpecularAtlas, bit 2: useRgss, bit 3: extendedColor
};
static_assert(sizeof(TitanVisResolveParams) == 384);

struct alignas(16) TitanRigidVertexParams {
    float Projection[16];
    float ViewRotation[16];
    float PrevCameraDelta[3];
    uint32_t Pad;
};
static_assert(sizeof(TitanRigidVertexParams) == 144);

struct alignas(16) TitanRigidPixelParams {
    float ViewRotation[16];
    float UnjitteredProjection[16];
    float PrevUnjitteredProjection[16];
    float PrevViewRotation[16];
    float AlphaCutoff;
    uint32_t HasTemporalHistory;
    uint32_t MaterialCount;
    uint32_t CompanionFlags;  // bit 0: hasOverlay, bit 1: hasAlphaTest, bit 2: isCutout
};
static_assert(sizeof(TitanRigidPixelParams) == 272);

struct alignas(16) TitanTranslucentVertexParams {
    float Projection[16];
    float Rotation[16];
    int32_t Camera[3];
    uint32_t ExtendedColor;
    float Fraction[3];
    uint32_t Pad;
};
static_assert(sizeof(TitanTranslucentVertexParams) == 160);

struct alignas(16) TitanTranslucentPixelParams {
    float FogColor[4];
    float FogDistances[4];
    float PixelSize[2];
    float Cutoff;
    uint32_t UseRgss;
};
static_assert(sizeof(TitanTranslucentPixelParams) == 48);

struct alignas(16) TitanTileClassifyParams {
    uint32_t Width;
    uint32_t Height;
    uint32_t Pad[2];
};
static_assert(sizeof(TitanTileClassifyParams) == 16);

struct alignas(16) TitanMaterialWord {
    uint32_t X;
    uint32_t Y;
    uint32_t Z;
    uint32_t W;
};
static_assert(sizeof(TitanMaterialWord) == 16);

using WorldCanvasSignature = LuisaRasterSignature<LuisaImage2DTag<float>>;

using TitanVisBufferSolidSignature = LuisaRasterSignature<
    TitanVisBufferParams,
    LuisaBindlessArrayTag>;

using TitanVisBufferCutoutSignature = LuisaRasterSignature<
    TitanVisBufferParams,
    LuisaBindlessArrayTag,
    LuisaImage2DTag<float>>;

using TitanVisResolveSignature = LuisaComputeSignature<
    TitanVisResolveParams,
    LuisaImage2DTag<uint32_t>,           // VisBuffer
    LuisaBindlessArrayTag,               // Bindless terrain pages
    LuisaBufferTag<TitanClusterInstanceData>,
    LuisaBufferTag<TitanMaterialWord>,   // GpuMaterialTable (4 x uint4 per material)
    LuisaImage2DTag<float>,              // BlockAtlas
    LuisaImage2DTag<float>,              // NormalAtlas
    LuisaImage2DTag<float>,              // SpecularAtlas
    LuisaRWImage2DTag<float>,            // GBufferA (RGBA8_UNORM)
    LuisaRWImage2DTag<uint32_t>,         // GBufferB (RGBA16_UINT)
    LuisaRWImage2DTag<uint32_t>,         // GBufferC (RGBA16_UINT)
    LuisaRWImage2DTag<float>,            // Velocity (RG16_FLOAT)
    LuisaRWImage2DTag<float>>;           // Reactive (R8_UNORM)

using TitanRigidGBufferSignature = LuisaRasterSignature<
    TitanRigidVertexParams,
    LuisaByteBufferTag,                  // luciora_rigid_instance_desc[]
    TitanRigidPixelParams,
    LuisaBufferTag<TitanMaterialWord>,   // GpuMaterialTable
    LuisaImage2DTag<float>,              // Albedo texture
    LuisaImage2DTag<float>>;             // Overlay texture

using TitanTileClassifySignature = LuisaComputeSignature<
    TitanTileClassifyParams,
    LuisaImage2DTag<uint32_t>,           // GBufferC
    LuisaImage2DTag<float>,              // MainDepth
    LuisaRWImage2DTag<uint32_t>>;        // TileMaterialMask

using TitanTranslucentSignature = LuisaRasterSignature<
    TitanTranslucentVertexParams,
    LuisaBindlessArrayTag,
    LuisaImage2DTag<float>,              // Lightmap (VS)
    TitanTranslucentPixelParams,
    LuisaImage2DTag<float>>;             // BlockAtlas (PS)

using TitanLdrForwardSignature = LuisaRasterSignature<
    TitanTranslucentVertexParams,
    LuisaBindlessArrayTag,
    LuisaImage2DTag<float>,              // Lightmap (VS)
    TitanTranslucentPixelParams,
    LuisaImage2DTag<float>>;             // BlockAtlas (PS)

using TitanDepthSignature = LuisaRasterSignature<
    TitanVisBufferParams,
    LuisaBindlessArrayTag>;

[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<WorldCanvasSignature> WorldCanvasShaderDesc() noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TitanVisBufferSolidSignature> TitanVisBufferSolidShaderDesc() noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TitanVisBufferCutoutSignature> TitanVisBufferCutoutShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaComputeShaderDesc<TitanVisResolveSignature> TitanVisBufferResolveShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TitanRigidGBufferSignature> TitanRigidGBufferShaderDesc(bool cutout = false) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaComputeShaderDesc<TitanTileClassifySignature> TitanTileClassifyShaderDesc() noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TitanTranslucentSignature> TitanTranslucentShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TitanTranslucentSignature> TitanTranslucentLdrShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TitanLdrForwardSignature> TitanLdrForwardShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TitanDepthSignature> TitanDepthShaderDesc() noexcept;

}  // namespace luciora::compiler
