#pragma once

#include <luciora/shader/luisa_compiler.h>

#include <cstdint>

namespace luciora::compiler {

struct TerrainParameters {
    float Projection[16], Rotation[16];
    int32_t Camera[3];
    float Cutoff;
    float Fraction[3];
    uint32_t ExtendedColor;
    float Color[4], Fog[4], Pixel[2];
    uint32_t Features, UseRgss;
};
static_assert(sizeof(TerrainParameters) == 208);

struct alignas(16) TerrainHeapWord {
    uint32_t X;
    uint32_t Y;
    uint32_t Z;
    uint32_t W;
};
static_assert(sizeof(TerrainHeapWord) == 16);

using RigidDepthSignature = LuisaRasterSignature<TerrainParameters>;
using TerrainDepthSignature = LuisaRasterSignature<TerrainParameters, LuisaBufferTag<TerrainHeapWord>>;
using TerrainForwardSignature = LuisaRasterSignature<
    TerrainParameters,
    LuisaBufferTag<TerrainHeapWord>,
    LuisaImage2DTag<float>,
    TerrainParameters,
    LuisaImage2DTag<float>,
    LuisaImage2DTag<float>,
    LuisaImage2DTag<float>,
    LuisaImage2DTag<float>,
    LuisaImage2DTag<float>>;

[[nodiscard]] LuisaRasterShaderDesc<RigidDepthSignature> RigidDepthShaderDesc() noexcept;
[[nodiscard]] LuisaRasterShaderDesc<TerrainDepthSignature> TerrainDepthShaderDesc() noexcept;
[[nodiscard]] LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSolidShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LuisaRasterShaderDesc<TerrainForwardSignature> TerrainCutoutShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LuisaRasterShaderDesc<TerrainForwardSignature> TerrainSolidHdrShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LuisaRasterShaderDesc<TerrainForwardSignature> TerrainCutoutHdrShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LuisaRasterShaderDesc<TerrainForwardSignature> TerrainTranslucentShaderDesc(uint32_t filterMode = 3u) noexcept;
[[nodiscard]] LuisaRasterShaderDesc<TerrainForwardSignature> TerrainTranslucentHdrShaderDesc(uint32_t filterMode = 3u) noexcept;

}  // namespace luciora::compiler
