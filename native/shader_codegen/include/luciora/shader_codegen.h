#pragma once

#include <luciora/shader_artifact.h>

#include <luisa/backends/common/dxil/dxil_codegen/target.h>
#include <luisa/backends/common/spirv/spirv_codegen/target_feature_mask.h>

namespace luisa::compute {
class Function;
struct ShaderOption;
}  // namespace luisa::compute

namespace luciora::shader_codegen {

struct SpirvTarget {
    // LC's persistent SPIR-V feature masks for the enabled logical device.
    lc::spirv::SpirvTargetFeatureMask EnabledFeatures{};
    lc::spirv::SpirvTargetFeatureMask2 EnabledFeatures2{};
    bool AllowIndirectDispatch{true};
    lc::spirv::SpirvRasterFeatureMask EnabledRasterFeatures{};
};

// Synchronous: keep the kernel's FunctionBuilder alive until the call returns.
// The result owns its bytecode and metadata independently of the AST.
[[nodiscard]] LUCIORA_SHADER_CODEGEN_API CompileResult CompileDxil(
    luisa::compute::Function kernel, const luisa::compute::ShaderOption& options, const lc::dxil::DxilTarget& target = {});

[[nodiscard]] LUCIORA_SHADER_CODEGEN_API CompileResult CompileSpirv(
    luisa::compute::Function kernel, const luisa::compute::ShaderOption& options, const SpirvTarget& target = {});

// Pass target snapshots by value or reference; compiler policy and validation run in the DLL.
[[nodiscard]] LUCIORA_SHADER_CODEGEN_API RasterCompileResult CompileRasterDxil(
    const luisa::compute::MeshFormat& mesh, luisa::compute::Function vertex, luisa::compute::Function pixel,
    const luisa::compute::ShaderOption& options, const lc::dxil::DxilTarget& target = {});

[[nodiscard]] LUCIORA_SHADER_CODEGEN_API RasterCompileResult CompileRasterSpirv(
    const luisa::compute::MeshFormat& mesh, luisa::compute::Function vertex, luisa::compute::Function pixel,
    const luisa::compute::ShaderOption& options, const SpirvTarget& target = {});

}  // namespace luciora::shader_codegen
