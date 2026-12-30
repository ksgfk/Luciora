#pragma once

#include <luciora/platform.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

#if defined(LUCIORA_SHADER_CODEGEN_EXPORTS)
#define LUCIORA_SHADER_CODEGEN_API LUCIORA_EXPORT
#else
#define LUCIORA_SHADER_CODEGEN_API LUCIORA_IMPORT
#endif

namespace luciora::shader_codegen {

enum class BindingType : std::uint8_t {
    ConstantBuffer,
    SrvTextureHeap,
    UavTextureHeap,
    SrvBufferHeap,
    UavBufferHeap,
    CbvBufferHeap,
    SamplerHeap,
    StructuredBuffer,
    WritableStructuredBuffer,
    ConstantValue,
    SpirvAccel,
    SpirvAccelInstance,
    SpirvWritableAccelInstance,
    SpirvBindlessBufferMetadata,
    SpirvIndirectDispatch
};

struct ShaderBinding {
    BindingType Type;
    std::uint32_t Space;     // Descriptor set on Vulkan.
    std::uint32_t Register;  // Binding number on Vulkan.
    std::uint32_t ArraySize;
};

enum class ArgumentAccess : std::uint8_t {
    None,
    Read,
    Write,
    ReadWrite
};

struct ShaderArgument {
    std::uint32_t Uid;
    ArgumentAccess Access;
    std::string TypeDescription;
};

struct PrintFormat {
    std::string Format;
    std::string TypeDescription;
};

struct WaveSize {
    std::uint32_t LaneCount{};
    std::uint32_t MinLanes{};
    std::uint32_t MaxLanes{};
    std::uint32_t PreferredLanes{};
};

struct DxilBinary {
    std::vector<std::byte> Bytes;
    std::array<std::uint8_t, 16> ShaderHash{};
    std::array<std::uint64_t, 2> ArgumentTypeHash{};
    std::uint32_t ShaderModelMajor{};
    std::uint32_t ShaderModelMinor{};
    std::optional<WaveSize> Wave;
    std::uint32_t ValidationWordCount{};
    std::uint32_t CodegenAbiVersion{};
    std::uint64_t RequiredFeatures{};
};

struct SpirvBinary {
    std::vector<std::uint32_t> Words;
    std::vector<std::byte> ConstantUboData;
    std::uint32_t PushConstantSize{};
    // LC's persistent feature masks and one role mask per AST argument.
    std::uint64_t RequiredFeatures{};
    std::uint64_t RequiredFeatures2{};
    std::vector<std::uint32_t> ArgumentRoles;
};

struct ShaderArtifact {
    std::variant<DxilBinary, SpirvBinary> Binary;
    std::string EntryPoint;
    std::array<std::uint32_t, 3> BlockSize{};
    // Binding order is the backend layout. Argument order is the kernel signature.
    std::vector<ShaderBinding> Bindings;
    std::vector<ShaderArgument> Arguments;
    std::vector<PrintFormat> Printers;
    bool UsesBindlessBuffers{};
    bool UsesBindlessTextures2D{};
    bool UsesBindlessTextures3D{};

    // The view borrows the binary and keeps SPIR-V in its native word-aligned storage.
    [[nodiscard]] constexpr std::span<const std::byte> Bytecode() const& {
        if (const auto* dxil = std::get_if<DxilBinary>(&Binary)) {
            return dxil->Bytes;
        }
        return std::as_bytes(std::span{std::get<SpirvBinary>(Binary).Words});
    }

    std::span<const std::byte> Bytecode() const&& = delete;
};

enum class DiagnosticSeverity : std::uint8_t {
    Info,
    Warning,
    Error
};

struct Diagnostic {
    DiagnosticSeverity Severity;
    std::string Stage;
    std::string Message;
};

struct CompileResult {
    // Only successful compilations have an artifact. Warnings may accompany it.
    std::optional<ShaderArtifact> Artifact;
    std::vector<Diagnostic> Diagnostics;

    [[nodiscard]] LUCIORA_SHADER_CODEGEN_API std::string FormatDiagnostics() const;
};

}  // namespace luciora::shader_codegen
