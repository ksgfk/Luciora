#pragma once

#include "shader/luisa_compiler.h"

#include <cstdint>

namespace luciora::compiler {

struct TerrainVertexParameters {
    float Projection[16];
    float Rotation[16];
    int32_t Camera[3];
    uint32_t ExtendedColor;
    float Fraction[3];
    uint32_t Pad;
};
static_assert(sizeof(TerrainVertexParameters) == 160);

struct TerrainPixelParameters {
    float Color[4];
    float Fog[4];
    float Pixel[2];
    float Cutoff;
    uint32_t Features;
    uint32_t UseRgss;
    uint32_t Pad;
};
static_assert(sizeof(TerrainPixelParameters) == 56);

struct alignas(16) TerrainHeapWord {
    uint32_t X;
    uint32_t Y;
    uint32_t Z;
    uint32_t W;
};
static_assert(sizeof(TerrainHeapWord) == 16);

using RigidDepthSignature = LuisaRasterSignature<TerrainVertexParameters>;
using TerrainDepthSignature = LuisaRasterSignature<TerrainVertexParameters, LuisaBufferTag<TerrainHeapWord>>;
using TerrainBindlessDepthSignature = LuisaRasterSignature<TerrainVertexParameters, LuisaBindlessArrayTag>;
using TerrainForwardSignature = LuisaRasterSignature<
    TerrainVertexParameters,
    LuisaBufferTag<TerrainHeapWord>,
    LuisaImage2DTag<float>,
    TerrainPixelParameters,
    LuisaImage2DTag<float>,
    LuisaImage2DTag<float>,
    LuisaImage2DTag<float>,
    LuisaImage2DTag<float>,
    LuisaImage2DTag<float>>;
using TerrainBindlessForwardSignature = LuisaRasterSignature<
    TerrainVertexParameters,
    LuisaBindlessArrayTag,
    LuisaImage2DTag<float>,
    TerrainPixelParameters,
    LuisaImage2DTag<float>,
    LuisaImage2DTag<float>,
    LuisaImage2DTag<float>,
    LuisaImage2DTag<float>,
    LuisaImage2DTag<float>>;

[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<RigidDepthSignature> RigidDepthShaderDesc() noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainDepthSignature> TerrainDepthShaderDesc() noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSolidShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainForwardSignature> TerrainCutoutShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSolidHdrShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainForwardSignature> TerrainCutoutHdrShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainForwardSignature> TerrainTranslucentShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainForwardSignature> TerrainTranslucentHdrShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainDepthSignature> TerrainSlimDepthShaderDesc() noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSlimSolidShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSlimCutoutShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSlimSolidHdrShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSlimCutoutHdrShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSlimTranslucentShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSlimTranslucentHdrShaderDesc(uint32_t filterMode = 3u) noexcept;

[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainBindlessDepthSignature> TerrainBindlessDepthShaderDesc() noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainBindlessSolidShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainBindlessCutoutShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainBindlessSolidHdrShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainBindlessCutoutHdrShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainBindlessTranslucentShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainBindlessTranslucentHdrShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainBindlessDepthSignature> TerrainSlimBindlessDepthShaderDesc() noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainSlimBindlessSolidShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainSlimBindlessCutoutShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainSlimBindlessSolidHdrShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainSlimBindlessCutoutHdrShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainSlimBindlessTranslucentShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LUCIORA_LUISA_ADAPTER_API LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainSlimBindlessTranslucentHdrShaderDesc(uint32_t filterMode = 3u) noexcept;

}  // namespace luciora::compiler
