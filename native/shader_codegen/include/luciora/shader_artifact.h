#pragma once

#include <luisa/ast/usage.h>
#include <luisa/backends/common/dxil/dxil_codegen/target.h>
#include <luisa/backends/common/shader_abi/raster_plan.h>
#include <luisa/backends/common/shader_abi/shader_property.h>
#include <luisa/backends/common/spirv/spirv_codegen/kernel_argument_role.h>
#include <luisa/backends/common/spirv/spirv_codegen/target_feature_mask.h>
#include <luisa/core/basic_types.h>
#include <luisa/core/stl/memory.h>
#include <luisa/core/stl/optional.h>
#include <luisa/core/stl/string.h>
#include <luisa/core/stl/variant.h>
#include <luisa/core/stl/vector.h>
#include <luisa/runtime/rhi/argument.h>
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

struct RasterDxilBinary {
    luisa::vector<std::byte> VertexBytes, FragmentBytes;
    std::array<std::uint8_t, 16> VertexHash{}, FragmentHash{};
    std::array<std::uint64_t, 2> ArgumentTypeHash{};
    luisa::dxil::ShaderModel VertexModel{}, FragmentModel{};
    std::uint32_t ValidationWordCount{}, CodegenAbiVersion{};
    lc::dxil::DxilTargetFeatureMask RequiredFeatures{};
    bool UsesBarycentrics{};
};

struct RasterSpirvBinary {
    std::vector<std::uint32_t> VertexWords, FragmentWords;
    luisa::vector<std::byte> ConstantUboData;
    std::uint32_t VertexPushConstantSize{}, FragmentPushConstantSize{};
    lc::spirv::SpirvTargetFeatureMask RequiredFeatures{};
    lc::spirv::SpirvTargetFeatureMask2 RequiredFeatures2{};
    lc::spirv::SpirvRasterFeatureMask RequiredRasterFeatures{};
    luisa::vector<lc::spirv::SpirvKernelArgumentRoleMask> ArgumentRoles;
};

enum class RasterStage : std::uint8_t {
    Vertex,
    Fragment
};

enum class RasterArgumentKind : std::uint8_t {
    Value,
    Buffer,
    Texture,
    BindlessArray,
    Accel,
    IndirectDispatchBuffer
};

inline constexpr std::uint32_t kNoSlot = UINT32_MAX;

struct RasterRootArgument {
    RasterStage Stage{};
    std::uint32_t Uid{}, StageArgumentIndex{};
    luisa::compute::Usage Access{};
    luisa::string TypeDescription;
    RasterArgumentKind Kind{};
    std::uint32_t TextureDimension{};
    lc::raster::ColorClass TextureClass{};
    std::uint32_t GlobalByteOffset{kNoSlot}, ByteSize{}, ElementStride{};
    // A sampled + writable image has two properties but at most one trailer record.
    std::uint32_t FirstBinding{kNoSlot}, BindingCount{}, MetadataIndex{kNoSlot};
    [[nodiscard]] bool IsResource() const noexcept { return Kind != RasterArgumentKind::Value; }
};

struct GlobalBlockLayout {
    std::uint32_t BindingIndex{kNoSlot};
    std::uint32_t PayloadBytes{}, TrailerOffset{}, TrailerCount{}, TrailerStride{}, TotalBytes{};
};

struct RasterShaderArtifact {
    static constexpr char kEntryPoint[] = "main";
    luisa::variant<RasterDxilBinary, RasterSpirvBinary> Binary;
    lc::raster::Interface Interface{};
    GlobalBlockLayout Global;
    luisa::vector<lc::shader_abi::Property> Bindings;
    luisa::vector<RasterRootArgument> Arguments;
    // Captures form a prefix of Arguments. Opaque LC handles are metadata only, never RadRay resources.
    luisa::vector<luisa::compute::Argument> Captures;
    luisa::vector<PrintFormat> Printers;
    std::uint32_t ConstantUboBinding{kNoSlot};
    bool UsesBindlessBuffers{}, UsesBindlessTextures2D{}, UsesBindlessTextures3D{};

    [[nodiscard]] luisa::span<const std::byte> VertexBytecode() const& {
        if (auto* dx = luisa::get_if<RasterDxilBinary>(&Binary)) return dx->VertexBytes;
        const auto bytes = std::as_bytes(std::span{luisa::get<RasterSpirvBinary>(Binary).VertexWords});
        return {bytes.data(), bytes.size()};
    }
    [[nodiscard]] luisa::span<const std::byte> FragmentBytecode() const& {
        if (auto* dx = luisa::get_if<RasterDxilBinary>(&Binary)) return dx->FragmentBytes;
        const auto bytes = std::as_bytes(std::span{luisa::get<RasterSpirvBinary>(Binary).FragmentWords});
        return {bytes.data(), bytes.size()};
    }
    luisa::span<const std::byte> VertexBytecode() const&& = delete;
    luisa::span<const std::byte> FragmentBytecode() const&& = delete;
};

struct RasterCompileResult {
    luisa::optional<RasterShaderArtifact> Artifact;
    luisa::vector<Diagnostic> Diagnostics;
    [[nodiscard]] LUCIORA_SHADER_CODEGEN_API luisa::string FormatDiagnostics() const;
};

}  // namespace luciora::shader_codegen
