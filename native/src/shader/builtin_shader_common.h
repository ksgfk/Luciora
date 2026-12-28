#pragma once

#include "shader/builtin_terrain_shaders.h"
#include "shader/titan_pipeline_shaders.h"

#include <luisa/dsl/func.h>
#include <luisa/dsl/raster/raster_kernel.h>
#include <luisa/dsl/sugar.h>
#include <luisa/dsl/syntax.h>

#include <array>
#include <cstdint>

namespace luciora::shaders {

struct ScreenVertexIn {
    uint32_t VertexId;
    [[nodiscard]] static auto luisa_compute_member_attributes() {
        return std::array{luisa::compute::Attribute{"vertex_id", ""}};
    }
};

struct TerrainVarying {
    luisa::float4 Position;
    luisa::float4 Color;
    luisa::float2 Uv;
    luisa::float2 Fog;
    float Visibility;
    LUISA_RASTER_VARYING_INTERPOLATION(
        CENTER_PERSPECTIVE,
        CENTER_PERSPECTIVE,
        CENTER_PERSPECTIVE,
        CENTER_PERSPECTIVE)
};

struct TerrainHdrOut {
    luisa::float4 Color;
    float Reactive;
};

}  // namespace luciora::shaders

LUISA_STRUCT(luciora::shaders::ScreenVertexIn, VertexId){};
LUISA_STRUCT(luciora::shaders::TerrainVertexParameters,
             Projection, Rotation, Camera, ExtendedColor, Fraction, Pad){};
LUISA_STRUCT(luciora::shaders::TerrainPixelParameters,
             Color, Fog, Pixel, Cutoff, Features, UseRgss, Pad){};
LUISA_STRUCT(luciora::shaders::TerrainVarying, Position, Color, Uv, Fog, Visibility){};
LUISA_STRUCT(luciora::shaders::TerrainHdrOut, Color, Reactive){};
LUISA_STRUCT(luciora::shaders::TitanClusterInstanceData,
             Origin, ClusterIdPlusOne, HotTexelOffset, ColdTexelOffset,
             DictTexelOffset, PageSlot, Visibility, Flags, ClusterTexelOffset, Pad){};

namespace luciora::shaders {

[[nodiscard]] luisa::compute::RasterStageKernel<luisa::float4(ScreenVertexIn)> MakeScreenVertexKernel();
[[nodiscard]] luisa::compute::Callable<float(float)> MakeDecodeSrgbCallable();
[[nodiscard]] luisa::compute::Callable<float(float)> MakeEncodeSrgbCallable();
[[nodiscard]] luisa::compute::Callable<luisa::float4x4(std::array<float, 16>)> MakeLoadMat4Callable();
[[nodiscard]] luisa::compute::SamplerFilter ResolveAtlasFilter(uint32_t filterMode, bool supportsAniso) noexcept;
[[nodiscard]] luisa::compute::Float4 SampleTerrainAtlasRgss(
    const luisa::compute::ImageVar<float>& atlas,
    const luisa::compute::Float2& uv,
    const luisa::compute::Float2& dx,
    const luisa::compute::Float2& dy,
    const luisa::compute::Float2& pixel,
    const luisa::compute::UInt& useRgss,
    luisa::compute::SamplerFilter atlasFilter);
[[nodiscard]] luisa::compute::Float4 ShadeTerrainPixel(
    const luisa::compute::Var<TerrainVarying>& in,
    const luisa::compute::Var<TerrainPixelParameters>& params,
    const luisa::compute::ImageVar<float>& atlas,
    const luisa::compute::ImageVar<float>& sky,
    const luisa::compute::ImageVar<float>& clouds,
    const luisa::compute::ImageVar<float>& cloudsDepth,
    const luisa::compute::ImageVar<float>& waterMask,
    bool cutout,
    bool linear,
    luisa::compute::SamplerFilter atlasFilter);

}  // namespace luciora::shaders
