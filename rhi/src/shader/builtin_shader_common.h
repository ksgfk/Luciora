#pragma once

#include <luisa/dsl/func.h>
#include <luisa/dsl/raster/raster_kernel.h>
#include <luisa/dsl/sugar.h>
#include <luisa/dsl/syntax.h>

#include <array>
#include <cstdint>

namespace luciora::compiler {

struct ScreenVertexIn {
    uint32_t VertexId;
    [[nodiscard]] static auto luisa_compute_member_attributes() noexcept {
        return std::array{luisa::compute::Attribute{"vertex_id", ""}};
    }
};

}  // namespace luciora::compiler

LUISA_STRUCT(luciora::compiler::ScreenVertexIn, VertexId){};

namespace luciora::compiler {

[[nodiscard]] luisa::compute::RasterStageKernel<luisa::float4(ScreenVertexIn)> MakeScreenVertexKernel();
[[nodiscard]] luisa::compute::Callable<float(float)> MakeDecodeSrgbCallable();
[[nodiscard]] luisa::compute::Callable<float(float)> MakeEncodeSrgbCallable();
[[nodiscard]] luisa::compute::Callable<luisa::float4x4(std::array<float, 16>)> MakeLoadMat4Callable();

}  // namespace luciora::compiler
