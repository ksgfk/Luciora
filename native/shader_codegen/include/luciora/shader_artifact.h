#pragma once

#include <luisa/ast/usage.h>
#include <luisa/backends/common/dxil/dxil_codegen/target.h>
#include <luisa/backends/common/shader_abi/shader_property.h>
#include <luisa/backends/common/spirv/spirv_codegen/kernel_argument_role.h>
#include <luisa/backends/common/spirv/spirv_codegen/target_feature_mask.h>
#include <luisa/core/basic_types.h>
#include <luisa/core/stl/memory.h>
#include <luisa/core/stl/optional.h>
#include <luisa/core/stl/string.h>
#include <luisa/core/stl/variant.h>
#include <luisa/core/stl/vector.h>
#include <dxil_builder/dxil_types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#if defined(_WIN32)
#if defined(LUCIORA_SHADER_CODEGEN_EXPORTS)
#define LUCIORA_SHADER_CODEGEN_API __declspec(dllexport)
#else
#define LUCIORA_SHADER_CODEGEN_API __declspec(dllimport)
#endif
#elif defined(__linux__)
#if defined(LUCIORA_SHADER_CODEGEN_EXPORTS)
#define LUCIORA_SHADER_CODEGEN_API __attribute__((visibility("default")))
#else
#define LUCIORA_SHADER_CODEGEN_API
#endif
#else
#error Unsupported Luciora platform
#endif

namespace luciora::shader_codegen {

struct ShaderArgument {
    std::uint32_t Uid;
    luisa::compute::Usage Access;
    luisa::string TypeDescription;
};

struct PrintFormat {
    luisa::string Format;
    luisa::string TypeDescription;
};

struct DxilBinary {
    luisa::vector<std::byte> Bytes;
    std::array<std::uint8_t, 16> ShaderHash{};
    std::array<std::uint64_t, 2> ArgumentTypeHash{};
    luisa::dxil::ShaderModel ShaderModel{};
    luisa::optional<luisa::dxil::WaveSize> Wave;
    std::uint32_t ValidationWordCount{};
    std::uint32_t CodegenAbiVersion{};
    lc::dxil::DxilTargetFeatureMask RequiredFeatures{lc::dxil::DxilTargetFeatureMask::None};
};

struct SpirvBinary {
    // Match SpirvResult::spv_bin so the compiled module can be moved here.
    std::vector<std::uint32_t> Words;
    luisa::vector<std::byte> ConstantUboData;
    std::uint32_t PushConstantSize{};
    // LC's persistent feature masks and one role mask per AST argument.
    lc::spirv::SpirvTargetFeatureMask RequiredFeatures{};
    lc::spirv::SpirvTargetFeatureMask2 RequiredFeatures2{};
    luisa::vector<lc::spirv::SpirvKernelArgumentRoleMask> ArgumentRoles;
};

struct ShaderArtifact {
    luisa::variant<DxilBinary, SpirvBinary> Binary;
    luisa::string EntryPoint;
    luisa::uint3 BlockSize{};
    // Binding order is the backend layout. Argument order is the kernel signature.
    luisa::vector<lc::shader_abi::Property> Bindings;
    luisa::vector<ShaderArgument> Arguments;
    luisa::vector<PrintFormat> Printers;
    bool UsesBindlessBuffers{};
    bool UsesBindlessTextures2D{};
    bool UsesBindlessTextures3D{};

    // The view borrows the binary and keeps SPIR-V in its native word-aligned storage.
    [[nodiscard]] constexpr luisa::span<const std::byte> Bytecode() const& {
        if (const auto* dxil = luisa::get_if<DxilBinary>(&Binary)) {
            return dxil->Bytes;
        }
        const auto bytes = std::as_bytes(std::span{luisa::get<SpirvBinary>(Binary).Words});
        return {bytes.data(), bytes.size()};
    }

    luisa::span<const std::byte> Bytecode() const&& = delete;
};

enum class DiagnosticSeverity : std::uint8_t {
    Info,
    Warning,
    Error
};

struct Diagnostic {
    DiagnosticSeverity Severity;
    luisa::string Stage;
    luisa::string Message;
};

struct CompileResult {
    // Only successful compilations have an artifact. Warnings may accompany it.
    luisa::optional<ShaderArtifact> Artifact;
    luisa::vector<Diagnostic> Diagnostics;

    [[nodiscard]] LUCIORA_SHADER_CODEGEN_API luisa::string FormatDiagnostics() const;
};

}  // namespace luciora::shader_codegen
