#include <luciora/shader_codegen.h>

#include <luisa/ast/function.h>
#include <luisa/ast/type.h>
#include <luisa/runtime/rhi/resource.h>
#include <dxil_codegen/entry.h>
#include <spirv_codegen/entry.h>

#include <utility>

namespace luciora::shader_codegen {
namespace {

CompileResult Failure(luisa::string stage, luisa::string message) {
    CompileResult result;
    result.Diagnostics.push_back({DiagnosticSeverity::Error, std::move(stage), std::move(message)});
    return result;
}

luisa::string ValidateKernel(luisa::compute::Function kernel, const luisa::compute::ShaderOption& options) {
    if (!kernel) return "Empty AST function.";
    if (kernel.tag() != luisa::compute::Function::Tag::KERNEL) return "Expected a compute kernel.";
    if (kernel.requires_cpu_custom_op()) return "GPU kernels cannot contain CPU callbacks.";
    if (!options.native_include.empty()) return "Native source injection is unsupported.";
    if (const auto* attribute = luisa::compute::cuda_only_shader_option_attribute(options)) {
        return luisa::string{"CUDA-only shader option: "} + attribute;
    }
    return {};
}

template <typename Result>
luisa::string_view ExtractMetadata(ShaderArtifact& artifact, luisa::compute::Function kernel, Result& native) {
    const auto arguments = kernel.arguments();
    if (native.argument_usages.size() != arguments.size()) return "Kernel argument count mismatch.";
    artifact.EntryPoint = "main";
    artifact.BlockSize = kernel.block_size();
    artifact.Bindings = std::move(native.properties);
    artifact.Arguments.reserve(arguments.size());
    for (const auto& [variable, usage] : native.argument_usages) {
        if (!variable.type() || variable.uid() != arguments[artifact.Arguments.size()].uid()) {
            return "Invalid kernel argument metadata.";
        }
        artifact.Arguments.push_back({variable.uid(), usage, luisa::string{variable.type()->description()}});
    }
    artifact.Printers.reserve(native.printers.size());
    for (auto& [format, type] : native.printers) {
        if (!type) return "Missing shader print type.";
        artifact.Printers.push_back({std::move(format), luisa::string{type->description()}});
    }
    return {};
}

DiagnosticSeverity ConvertSeverity(lc::dxil::DxilDiagnosticSeverity severity) {
    switch (severity) {
        case lc::dxil::DxilDiagnosticSeverity::Info: return DiagnosticSeverity::Info;
        case lc::dxil::DxilDiagnosticSeverity::Warning: return DiagnosticSeverity::Warning;
        case lc::dxil::DxilDiagnosticSeverity::Error: return DiagnosticSeverity::Error;
    }
    return DiagnosticSeverity::Error;
}

}  // namespace

CompileResult CompileDxil(luisa::compute::Function kernel, const luisa::compute::ShaderOption& options, const lc::dxil::DxilTarget& target) {
    if (auto error = ValidateKernel(kernel, options); !error.empty()) return Failure("input", std::move(error));
    auto native = lc::dxil::compile_dxil(kernel, options, target);
    const bool succeeded = native.succeeded();
    CompileResult result;
    result.Diagnostics.reserve(native.diagnostics.size());
    for (auto& diagnostic : native.diagnostics) {
        result.Diagnostics.push_back({ConvertSeverity(diagnostic.severity), std::move(diagnostic.stage), std::move(diagnostic.message)});
    }
    if (!succeeded) {
        if (result.Diagnostics.empty()) return Failure("dxil", "DXIL codegen returned no container.");
        return result;
    }

    auto& artifact = result.Artifact.emplace();
    if (const auto error = ExtractMetadata(artifact, kernel, native); !error.empty()) return Failure("abi", luisa::string{error});
    artifact.UsesBindlessBuffers = native.use_buffer_bindless;
    artifact.UsesBindlessTextures2D = native.use_tex2d_bindless;
    artifact.UsesBindlessTextures3D = native.use_tex3d_bindless;
    auto& binary = luisa::get<DxilBinary>(artifact.Binary);
    binary.Bytes = std::move(native.dxil_container);
    binary.ShaderHash = native.shader_hash;
    const auto& typeHash = native.type_md5.to_binary();
    binary.ArgumentTypeHash = {typeHash.data0, typeHash.data1};
    binary.ShaderModel = native.shader_model;
    binary.Wave = native.wave_size;
    binary.ValidationWordCount = native.validation_count;
    binary.CodegenAbiVersion = native.codegen_abi_version;
    binary.RequiredFeatures = native.required_target_features;
    return result;
}

CompileResult CompileSpirv(luisa::compute::Function kernel, const luisa::compute::ShaderOption& options, const SpirvTarget& target) {
    if (auto error = ValidateKernel(kernel, options); !error.empty()) return Failure("input", std::move(error));
    if ((target.EnabledFeatures & ~lc::spirv::target_feature::known_mask) != 0 ||
        (target.EnabledFeatures2 & ~lc::spirv::target_feature_v2::known_mask) != 0) {
        return Failure("target", "Unknown SPIR-V target feature bits.");
    }
    const auto features = lc::spirv::SpirvTargetFeatures::from_enabled_mask(target.EnabledFeatures, 0, target.EnabledFeatures2);
    if (kernel.requires_raytracing() && !features.ray_query) return Failure("target", "Ray queries are disabled.");
    auto native = lc::spirv::SpirvCodegenEntry::compile_spirv(kernel, options, features, true, target.AllowIndirectDispatch);
    if (native.spv_bin.empty()) return Failure("spirv", "SPIR-V codegen returned no module.");
    if (native.argument_roles.size() != native.argument_usages.size()) return Failure("abi", "SPIR-V argument role count mismatch.");

    CompileResult result;
    auto& artifact = result.Artifact.emplace();
    if (const auto error = ExtractMetadata(artifact, kernel, native); !error.empty()) return Failure("abi", luisa::string{error});
    artifact.UsesBindlessBuffers = native.useBufferBindless;
    artifact.UsesBindlessTextures2D = native.useTex2DBindless;
    artifact.UsesBindlessTextures3D = native.useTex3DBindless;
    auto& binary = artifact.Binary.emplace<SpirvBinary>();
    binary.Words = std::move(native.spv_bin);
    binary.ConstantUboData = std::move(native.constant_ubo_data);
    binary.PushConstantSize = native.push_constant_size;
    binary.RequiredFeatures = native.required_target_features;
    binary.RequiredFeatures2 = native.required_target_features2;
    binary.ArgumentRoles = std::move(native.argument_roles);
    return result;
}

}  // namespace luciora::shader_codegen
