#pragma once

#include <luciora/shader_artifact.h>

#include <cstdint>
#include <optional>

namespace luisa::compute {
class Function;
struct ShaderOption;
}  // namespace luisa::compute

namespace luciora::shader_codegen {

// Shader model 6.x and validator 1.x. Capabilities describe the target device.
struct DxilTarget {
    std::uint32_t MinShaderModelMinor{5};
    std::uint32_t MaxShaderModelMinor{5};
    std::uint32_t ValidatorMinor{7};
    bool EnableBindless{true};
    bool EnableRayQuery{};
    bool EnableWaveOps{true};
    std::uint32_t MinWaveLanes{32};
    std::uint32_t MaxWaveLanes{32};
    std::optional<WaveSize> DefaultWave;
    bool EnableInt64Atomics{};
    bool EnableInt64GroupSharedAtomics{};
    bool EnableShaderExecutionReordering{};
};

struct SpirvTarget {
    // LC's persistent SPIR-V feature masks for the enabled logical device.
    std::uint64_t EnabledFeatures{};
    std::uint64_t EnabledFeatures2{};
    bool AllowIndirectDispatch{true};
};

// Synchronous: keep the kernel's FunctionBuilder alive until the call returns.
// The result owns its bytecode and metadata independently of the AST.
[[nodiscard]] LUCIORA_SHADER_CODEGEN_API CompileResult CompileDxil(
    luisa::compute::Function kernel, const luisa::compute::ShaderOption& options, const DxilTarget& target = {});

[[nodiscard]] LUCIORA_SHADER_CODEGEN_API CompileResult CompileSpirv(
    luisa::compute::Function kernel, const luisa::compute::ShaderOption& options, const SpirvTarget& target = {});

}  // namespace luciora::shader_codegen
