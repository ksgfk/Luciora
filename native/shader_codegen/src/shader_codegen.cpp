#include <luciora/shader_codegen.h>

#include <luisa/ast/function.h>
#include <luisa/ast/type.h>
#include <luisa/ast/usage.h>
#include <luisa/runtime/rhi/resource.h>
#include <dxil_codegen/entry.h>
#include <spirv_codegen/entry.h>

#include <string_view>
#include <utility>

namespace luciora::shader_codegen {
namespace {

CompileResult Failure(std::string stage, std::string message) {
    CompileResult result;
    result.Diagnostics.push_back({DiagnosticSeverity::Error, std::move(stage), std::move(message)});
    return result;
}

std::string ValidateKernel(luisa::compute::Function kernel, const luisa::compute::ShaderOption& options) {
    if (!kernel) return "Empty AST function.";
    if (kernel.tag() != luisa::compute::Function::Tag::KERNEL) return "Expected a compute kernel.";
    if (kernel.requires_cpu_custom_op()) return "GPU kernels cannot contain CPU callbacks.";
    if (!options.native_include.empty()) return "Native source injection is unsupported.";
    if (const auto* attribute = luisa::compute::cuda_only_shader_option_attribute(options)) {
        return std::string{"CUDA-only shader option: "} + attribute;
    }
    return {};
}

std::optional<BindingType> ConvertBinding(lc::shader_abi::ShaderVariableType type) {
    using Type = lc::shader_abi::ShaderVariableType;
    switch (type) {
        case Type::ConstantBuffer: return BindingType::ConstantBuffer;
        case Type::SRVTextureHeap: return BindingType::SrvTextureHeap;
        case Type::UAVTextureHeap: return BindingType::UavTextureHeap;
        case Type::SRVBufferHeap: return BindingType::SrvBufferHeap;
        case Type::UAVBufferHeap: return BindingType::UavBufferHeap;
        case Type::CBVBufferHeap: return BindingType::CbvBufferHeap;
        case Type::SamplerHeap: return BindingType::SamplerHeap;
        case Type::StructuredBuffer: return BindingType::StructuredBuffer;
        case Type::RWStructuredBuffer: return BindingType::WritableStructuredBuffer;
        case Type::ConstantValue: return BindingType::ConstantValue;
        case Type::SPIRVAccel: return BindingType::SpirvAccel;
        case Type::SPIRVAccelInstance: return BindingType::SpirvAccelInstance;
        case Type::SPIRVAccelInstanceRW: return BindingType::SpirvWritableAccelInstance;
        case Type::SPIRVBindlessBufferMetadata: return BindingType::SpirvBindlessBufferMetadata;
        case Type::SPIRVIndirectDispatch: return BindingType::SpirvIndirectDispatch;
    }
    return std::nullopt;
}

std::optional<ArgumentAccess> ConvertAccess(luisa::compute::Usage usage) {
    using Usage = luisa::compute::Usage;
    switch (usage) {
        case Usage::NONE: return ArgumentAccess::None;
        case Usage::READ: return ArgumentAccess::Read;
        case Usage::WRITE: return ArgumentAccess::Write;
        case Usage::READ_WRITE: return ArgumentAccess::ReadWrite;
    }
    return std::nullopt;
}

template <typename Result>
std::string_view CopyMetadata(ShaderArtifact& artifact, luisa::compute::Function kernel, const Result& native) {
    const auto arguments = kernel.arguments();
    if (native.argument_usages.size() != arguments.size()) return "Kernel argument count mismatch.";
    const auto block = kernel.block_size();
    artifact.EntryPoint = "main";
    artifact.BlockSize = {block.x, block.y, block.z};
    artifact.Bindings.reserve(native.properties.size());
    for (const auto& property : native.properties) {
        const auto type = ConvertBinding(property.type);
        if (!type) return "Unknown binding type.";
        artifact.Bindings.push_back({*type, property.space_index, property.register_index, property.array_size});
    }
    artifact.Arguments.reserve(arguments.size());
    for (const auto& [variable, usage] : native.argument_usages) {
        const auto access = ConvertAccess(usage);
        if (!access || !variable.type() || variable.uid() != arguments[artifact.Arguments.size()].uid()) {
            return "Invalid kernel argument metadata.";
        }
        artifact.Arguments.push_back({variable.uid(), *access, std::string{variable.type()->description()}});
    }
    artifact.Printers.reserve(native.printers.size());
    for (const auto& [format, type] : native.printers) {
        if (!type) return "Missing shader print type.";
        artifact.Printers.push_back({std::string{format}, std::string{type->description()}});
    }
    return {};
}

lc::dxil::DxilTarget MakeDxilTarget(const DxilTarget& target) {
    lc::dxil::DxilTarget native;
    native.min_shader_model = luisa::dxil::ShaderModel::cs(6, target.MinShaderModelMinor);
    native.max_shader_model = luisa::dxil::ShaderModel::cs(6, target.MaxShaderModelMinor);
    native.validator_minor = target.ValidatorMinor;
    native.enable_bindless = target.EnableBindless;
    native.enable_ray_query = target.EnableRayQuery;
    native.enable_wave_ops = target.EnableWaveOps;
    native.wave_lane_count_min = target.MinWaveLanes;
    native.wave_lane_count_max = target.MaxWaveLanes;
    if (target.DefaultWave) {
        const auto& wave = *target.DefaultWave;
        native.default_wave_size = luisa::dxil::WaveSize{wave.LaneCount, wave.MinLanes, wave.MaxLanes, wave.PreferredLanes};
    }
    native.enable_int64_atomics = target.EnableInt64Atomics;
    native.enable_int64_group_shared_atomics = target.EnableInt64GroupSharedAtomics;
    native.enable_ser = target.EnableShaderExecutionReordering;
    return native;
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

CompileResult CompileDxil(luisa::compute::Function kernel, const luisa::compute::ShaderOption& options, const DxilTarget& target) {
    if (auto error = ValidateKernel(kernel, options); !error.empty()) return Failure("input", std::move(error));
    const auto native = lc::dxil::compile_dxil(kernel, options, MakeDxilTarget(target));
    CompileResult result;
    result.Diagnostics.reserve(native.diagnostics.size());
    for (const auto& diagnostic : native.diagnostics) {
        result.Diagnostics.push_back({ConvertSeverity(diagnostic.severity), std::string{diagnostic.stage}, std::string{diagnostic.message}});
    }
    if (!native.succeeded()) {
        if (result.Diagnostics.empty()) return Failure("dxil", "DXIL codegen returned no container.");
        return result;
    }

    auto& artifact = result.Artifact.emplace();
    if (const auto error = CopyMetadata(artifact, kernel, native); !error.empty()) return Failure("abi", std::string{error});
    artifact.UsesBindlessBuffers = native.use_buffer_bindless;
    artifact.UsesBindlessTextures2D = native.use_tex2d_bindless;
    artifact.UsesBindlessTextures3D = native.use_tex3d_bindless;
    auto& binary = std::get<DxilBinary>(artifact.Binary);
    binary.Bytes.assign(native.dxil_container.begin(), native.dxil_container.end());
    binary.ShaderHash = native.shader_hash;
    const auto& typeHash = native.type_md5.to_binary();
    binary.ArgumentTypeHash = {typeHash.data0, typeHash.data1};
    binary.ShaderModelMajor = native.shader_model.major;
    binary.ShaderModelMinor = native.shader_model.minor;
    if (native.wave_size) {
        const auto& wave = *native.wave_size;
        binary.Wave = WaveSize{wave.lane_count, wave.min_lanes, wave.max_lanes, wave.preferred_lanes};
    }
    binary.ValidationWordCount = native.validation_count;
    binary.CodegenAbiVersion = native.codegen_abi_version;
    binary.RequiredFeatures = static_cast<std::uint64_t>(native.required_target_features);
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
    if (const auto error = CopyMetadata(artifact, kernel, native); !error.empty()) return Failure("abi", std::string{error});
    artifact.UsesBindlessBuffers = native.useBufferBindless;
    artifact.UsesBindlessTextures2D = native.useTex2DBindless;
    artifact.UsesBindlessTextures3D = native.useTex3DBindless;
    auto& binary = artifact.Binary.emplace<SpirvBinary>();
    binary.Words = std::move(native.spv_bin);
    binary.ConstantUboData.assign(native.constant_ubo_data.begin(), native.constant_ubo_data.end());
    binary.PushConstantSize = native.push_constant_size;
    binary.RequiredFeatures = native.required_target_features;
    binary.RequiredFeatures2 = native.required_target_features2;
    binary.ArgumentRoles.assign(native.argument_roles.begin(), native.argument_roles.end());
    return result;
}

}  // namespace luciora::shader_codegen
