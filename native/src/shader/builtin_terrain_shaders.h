#pragma once

#include "compiler/luisa_compiler.h"

#include <cstdint>

namespace luciora::shaders {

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

using RigidDepthSignature = compiler::LuisaRasterSignature<TerrainVertexParameters>;
using TerrainDepthSignature = compiler::LuisaRasterSignature<TerrainVertexParameters, compiler::LuisaBufferTag<TerrainHeapWord>>;
using TerrainBindlessDepthSignature = compiler::LuisaRasterSignature<TerrainVertexParameters, compiler::LuisaBindlessArrayTag>;
using TerrainCutoutDepthSignature = compiler::LuisaRasterSignature<
    TerrainVertexParameters,
    compiler::LuisaBufferTag<TerrainHeapWord>,
    TerrainPixelParameters,
    compiler::LuisaImage2DTag<float>>;
using TerrainBindlessCutoutDepthSignature = compiler::LuisaRasterSignature<
    TerrainVertexParameters,
    compiler::LuisaBindlessArrayTag,
    TerrainPixelParameters,
    compiler::LuisaImage2DTag<float>>;
using TerrainForwardSignature = compiler::LuisaRasterSignature<
    TerrainVertexParameters,
    compiler::LuisaBufferTag<TerrainHeapWord>,
    compiler::LuisaImage2DTag<float>,
    TerrainPixelParameters,
    compiler::LuisaImage2DTag<float>,
    compiler::LuisaImage2DTag<float>,
    compiler::LuisaImage2DTag<float>,
    compiler::LuisaImage2DTag<float>,
    compiler::LuisaImage2DTag<float>>;
using TerrainBindlessForwardSignature = compiler::LuisaRasterSignature<
    TerrainVertexParameters,
    compiler::LuisaBindlessArrayTag,
    compiler::LuisaImage2DTag<float>,
    TerrainPixelParameters,
    compiler::LuisaImage2DTag<float>,
    compiler::LuisaImage2DTag<float>,
    compiler::LuisaImage2DTag<float>,
    compiler::LuisaImage2DTag<float>,
    compiler::LuisaImage2DTag<float>>;

[[nodiscard]] compiler::LuisaRasterShaderDesc<RigidDepthSignature> RigidDepthShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainDepthSignature> TerrainDepthShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainCutoutDepthSignature> TerrainCutoutDepthShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSolidShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainForwardSignature> TerrainCutoutShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSolidHdrShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainForwardSignature> TerrainCutoutHdrShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainForwardSignature> TerrainTranslucentShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainForwardSignature> TerrainTranslucentHdrShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainDepthSignature> TerrainSlimDepthShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainCutoutDepthSignature> TerrainSlimCutoutDepthShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSlimSolidShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSlimCutoutShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSlimSolidHdrShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSlimCutoutHdrShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSlimTranslucentShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSlimTranslucentHdrShaderDesc(uint32_t filterMode = 3u) noexcept;

[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainBindlessDepthSignature> TerrainBindlessDepthShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainBindlessCutoutDepthSignature> TerrainBindlessCutoutDepthShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainBindlessSolidShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainBindlessCutoutShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainBindlessSolidHdrShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainBindlessCutoutHdrShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainBindlessTranslucentShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainBindlessTranslucentHdrShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainBindlessDepthSignature> TerrainSlimBindlessDepthShaderDesc() noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainBindlessCutoutDepthSignature> TerrainSlimBindlessCutoutDepthShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainSlimBindlessSolidShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainSlimBindlessCutoutShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainSlimBindlessSolidHdrShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainSlimBindlessCutoutHdrShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainSlimBindlessTranslucentShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] compiler::LuisaRasterShaderDesc<TerrainBindlessForwardSignature> TerrainSlimBindlessTranslucentHdrShaderDesc(uint32_t filterMode = 3u) noexcept;

}  // namespace luciora::shaders
