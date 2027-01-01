#include <luciora/shader_codegen.h>

#include <luisa/ast/function.h>
#include <luisa/ast/type.h>
#include <luisa/runtime/rhi/resource.h>
#include <dxil_codegen/raster.h>
#include <spirv_codegen/raster.h>
#include <luisa/backends/common/argument_block_layout.h>
#include <luisa/backends/common/storage_buffer_metadata.h>

#include <utility>

namespace luciora::shader_codegen {
namespace {

CompileResult Failure(luisa::string stage, luisa::string message) {
    CompileResult result;
    result.Diagnostics.push_back({DiagnosticSeverity::Error, std::move(stage), std::move(message)});
    return result;
}

bool ValidTarget(const SpirvTarget& target) {
    return !(target.EnabledFeatures & ~lc::spirv::target_feature::known_mask) &&
           !(target.EnabledFeatures2 & ~lc::spirv::target_feature_v2::known_mask) &&
           !(target.EnabledRasterFeatures & ~lc::spirv::raster_feature::kKnownMask);
}

luisa::string ValidateKernel(luisa::compute::Function kernel, const luisa::compute::ShaderOption& options, bool raster = false) {
    if (!kernel) return "Empty AST function.";
    using Tag = luisa::compute::Function::Tag;
    if (kernel.tag() != (raster ? Tag::RASTER_STAGE : Tag::KERNEL)) return raster ? "Expected a raster stage." : "Expected a compute kernel.";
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
    if (!ValidTarget(target)) {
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

namespace {
using Stage = lc::raster::Stage;
using PropertyKind = lc::shader_abi::ShaderVariableType;
using luisa::compute::Function, luisa::compute::MeshFormat, luisa::compute::ShaderOption, luisa::compute::Usage;

luisa::string Phase(Stage stage, luisa::string_view name) {
    luisa::string text = stage == Stage::vertex ? "vs:" : "ps:";
    text.append(name.data(), name.size());
    return text;
}

luisa::string_view MapBindings(RasterShaderArtifact& out);

// The native raster compilers publish the merged property and usage tables on the vertex result.
// Replay their shared allocator while the stage-local AST types are still alive.
template <class Native>
luisa::string_view Layout(RasterShaderArtifact& out, const lc::raster::Plan& plan, const Native& native) {
    const auto& usages = native.argument_usages;
    const auto* dx = luisa::get_if<RasterDxilBinary>(&out.Binary);
    const auto* vk = luisa::get_if<RasterSpirvBinary>(&out.Binary);
    if (plan.roots.size() != usages.size() || (vk && vk->ArgumentRoles.size() != usages.size())) return "Raster argument count mismatch.";
    out.Captures = plan.bindings;
    for (const auto& [format, type] : native.printers) {
        if (!type) return "Missing raster print type.";
        out.Printers.push_back({format, luisa::string{type->description()}});
    }
    auto& block = out.Global;
    out.Arguments.reserve(plan.roots.size());
    lc::ArgumentBlockLayout layout;
    for (auto root : plan.roots) {
        const auto& [variable, usage] = usages[out.Arguments.size()];
        const auto* type = root.type;
        if (variable.type() != type || variable.uid() != plan.function(root.stage).arguments()[root.index].uid()) return "Invalid raster argument identity.";
        auto& arg = out.Arguments.emplace_back();
        arg.Stage = root.stage == Stage::vertex ? RasterStage::Vertex : RasterStage::Fragment;
        arg.Uid = variable.uid();
        arg.StageArgumentIndex = root.index;
        arg.Access = usage;
        arg.TypeDescription = luisa::string{type->description()};
        if (type->is_buffer()) {
            arg.Kind = RasterArgumentKind::Buffer;
            arg.ElementStride = type->element() ? static_cast<uint32_t>(type->element()->size()) : 0;
        } else if (type->is_texture()) {
            arg.Kind = RasterArgumentKind::Texture;
            arg.TextureDimension = static_cast<uint32_t>(type->dimension());
            arg.TextureClass = lc::raster::color_class(type->element());
        } else if (type->is_bindless_array()) {
            arg.Kind = RasterArgumentKind::BindlessArray;
        } else if (type->is_accel()) {
            arg.Kind = RasterArgumentKind::Accel;
        } else if (type->is_custom()) {
            if (type->description() != "LC_IndirectDispatchBuffer") return "Unexpected raster resource type.";
            arg.Kind = RasterArgumentKind::IndirectDispatchBuffer;
            arg.ElementStride = sizeof(uint32_t);
        } else {
            size_t offset{};
            if (!layout.append(type->size(), type->alignment(), offset)) return lc::argument_block_layout_status_name(layout.status());
            arg.GlobalByteOffset = static_cast<uint32_t>(offset);
            arg.ByteSize = static_cast<uint32_t>(type->size());
            continue;
        }
        if (dx ? dx->ValidationWordCount != 0 : (type->is_buffer() || type->is_texture())) arg.MetadataIndex = block.TrailerCount++;
    }
    if (dx && dx->ValidationWordCount != block.TrailerCount) return "Invalid DXIL validation count.";
    block.PayloadBytes = static_cast<uint32_t>(layout.size());
    block.TrailerStride = dx ? sizeof(uint32_t) : sizeof(lc::StorageBufferMetadata);
    lc::ArgumentBlockTrailerLayout trailer{};
    if (dx) {
        trailer.validation_count = block.TrailerCount;
        trailer.validation_stride = block.TrailerStride;
    } else {
        trailer.metadata_count = block.TrailerCount;
        trailer.metadata_stride = block.TrailerStride;
        trailer.metadata_alignment = alignof(lc::StorageBufferMetadata);
    }
    lc::ArgumentBlockTrailerPlacement placement{};
    if (!layout.append_trailers(trailer, placement)) return lc::argument_block_layout_status_name(layout.status());
    block.TrailerOffset = static_cast<uint32_t>(dx ? placement.validation_offset : placement.metadata_offset);
    block.TotalBytes = static_cast<uint32_t>(placement.final_size);
    return MapBindings(out);
}

// Bindings are indices into the merged property table, independent of API register/set numbering.
luisa::string_view MapBindings(RasterShaderArtifact& out) {
    auto& block = out.Global;
    const auto* vk = luisa::get_if<RasterSpirvBinary>(&out.Binary);
    uint32_t cursor = 0;
    auto take = [&](PropertyKind kind, uint32_t count = 1) {
        if (cursor >= out.Bindings.size()) return false;
        const auto& p = out.Bindings[cursor];
        if (p.type != kind || p.array_size != count) return false;
        ++cursor;
        return true;
    };
    if (!vk && (!take(PropertyKind::ConstantValue) || out.Bindings[0].space_index != 4 || out.Bindings[0].register_index)) return "Invalid DXIL draw constants.";
    if (!take(PropertyKind::SamplerHeap, 16) || out.Bindings[cursor - 1].space_index != 1 || out.Bindings[cursor - 1].register_index) return "Invalid sampler heap.";
    if (block.TotalBytes) {
        block.BindingIndex = cursor;
        if (!take(PropertyKind::StructuredBuffer)) return "Missing _Global.";
    }
    if (vk && !vk->ConstantUboData.empty()) {
        out.ConstantUboBinding = cursor;
        if (!take(PropertyKind::ConstantBuffer)) return "Missing constant UBO.";
    }
    if ((out.UsesBindlessBuffers && !take(PropertyKind::SRVBufferHeap, UINT32_MAX)) ||
        (out.UsesBindlessTextures2D && !take(PropertyKind::SRVTextureHeap, UINT32_MAX)) ||
        (out.UsesBindlessTextures3D && !take(PropertyKind::SRVTextureHeap, UINT32_MAX))) return "Invalid bindless heaps.";
    for (size_t i = 0; i < out.Arguments.size(); ++i) {
        auto& arg = out.Arguments[i];
        if (!arg.IsResource()) continue;
        arg.FirstBinding = cursor;
        const bool write = arg.Access == Usage::WRITE || arg.Access == Usage::READ_WRITE;
        if (arg.Kind == RasterArgumentKind::Texture) {
            if (arg.Access != Usage::WRITE && !take(PropertyKind::SRVTextureHeap)) return "Missing texture SRV.";
            if (write && !take(PropertyKind::UAVTextureHeap)) return "Missing texture UAV.";
        } else if (arg.Kind == RasterArgumentKind::BindlessArray) {
            if (!take(PropertyKind::StructuredBuffer)) return "Missing bindless slot table.";
            if (vk) take(PropertyKind::SPIRVBindlessBufferMetadata);
        } else if (arg.Kind == RasterArgumentKind::IndirectDispatchBuffer) {
            if (!take(PropertyKind::RWStructuredBuffer)) return "Missing indirect dispatch UAV.";
        } else if (arg.Kind == RasterArgumentKind::Accel) {
            if (vk) {
                const auto role = vk->ArgumentRoles[i];
                if ((role & lc::spirv::kernel_argument_role::accel_traversal) && !take(PropertyKind::SPIRVAccel)) return "Missing acceleration structure.";
                if ((role & lc::spirv::kernel_argument_role::accel_instance) && !take(PropertyKind::SPIRVAccelInstance) &&
                    !take(PropertyKind::SPIRVAccelInstanceRW)) return "Missing instance buffer.";
            } else if (write) {
                if (!take(PropertyKind::RWStructuredBuffer)) return "Missing DXIL acceleration structure UAV.";
            } else if (!take(PropertyKind::StructuredBuffer) || !take(PropertyKind::StructuredBuffer))
                return "Missing DXIL acceleration structure SRVs.";
        } else if (!take(write ? PropertyKind::RWStructuredBuffer : PropertyKind::StructuredBuffer)) {
            return "Missing buffer binding.";
        }
        arg.BindingCount = cursor - arg.FirstBinding;
        if (!arg.BindingCount) arg.FirstBinding = kNoSlot;
    }
    if (!out.Printers.empty() && (!take(PropertyKind::RWStructuredBuffer) || !take(PropertyKind::RWStructuredBuffer))) return "Missing raster print UAVs.";
    if (cursor != out.Bindings.size()) return "Unexpected raster bindings.";
    return {};
}

template <class Target>
RasterCompileResult CompileRaster(const MeshFormat& mesh, Function vertex, Function pixel, const ShaderOption& options, const Target& target) {
    RasterCompileResult result;
    auto error = [&](luisa::string stage, luisa::string_view message) {
        result.Diagnostics.push_back({DiagnosticSeverity::Error, std::move(stage), luisa::string{message}});
    };
    if (auto e = ValidateKernel(vertex, options, true); !e.empty()) error("vs:input", e);
    if (auto e = ValidateKernel(pixel, options, true); !e.empty()) error("ps:input", e);
    if (options.compile_only) error("input", "Raster AOT is unsupported.");
    if constexpr (std::is_same_v<Target, SpirvTarget>) {
        if (!ValidTarget(target)) error("target", "Unknown SPIR-V target feature bits.");
    } else if (auto reason = target.validate_reason(); !reason.empty()) {
        error("target", reason);
    } else if (!target.max_shader_model.at_least(6, 2)) {
        error("target", "Native DXIL raster precision requires Shader Model 6.2 or higher.");
    }
    if (!result.Diagnostics.empty()) return result;
    const auto plan = lc::raster::make_plan(mesh, vertex, pixel, options);
    if (!plan.diagnostic.empty()) {
        error(Phase(plan.diagnostic_stage, "plan"), plan.diagnostic);
        return result;
    }
    RasterShaderArtifact out;
    luisa::string_view layoutError;
    if constexpr (std::is_same_v<Target, SpirvTarget>) {
        const auto features = lc::spirv::SpirvTargetFeatures::from_enabled_mask(target.EnabledFeatures, target.EnabledRasterFeatures, target.EnabledFeatures2);
        auto native = lc::spirv::SpirvCodegenEntry::compile_raster(plan, options, features);
        for (const auto& d : native.diagnostics()) error(Phase(d.stage, d.phase), d.message);
        if (!native.succeeded()) {
            if (result.Diagnostics.empty()) error("spirv", "Incomplete SPIR-V raster pair.");
            return result;
        }
        const auto& vs = native.vertex();
        const auto& ps = native.fragment();
        out.Interface = plan.interface_layout(native.depth(), native.fragment_storage_resources());
        out.Bindings = vs.properties;
        out.UsesBindlessBuffers = vs.useBufferBindless;
        out.UsesBindlessTextures2D = vs.useTex2DBindless;
        out.UsesBindlessTextures3D = vs.useTex3DBindless;
        auto& bin = out.Binary.emplace<RasterSpirvBinary>();
        // LC exposes immutable validated raster modules. Copy once into the owning artifact.
        bin.VertexWords = vs.spv_bin;
        bin.FragmentWords = ps.spv_bin;
        bin.ConstantUboData = vs.constant_ubo_data;
        bin.VertexPushConstantSize = vs.push_constant_size;
        bin.FragmentPushConstantSize = ps.push_constant_size;
        bin.RequiredFeatures = vs.required_target_features;
        bin.RequiredFeatures2 = vs.required_target_features2;
        bin.RequiredRasterFeatures = native.required_raster_features();
        bin.ArgumentRoles = vs.argument_roles;
        layoutError = Layout(out, plan, vs);
    } else {
        // The SDK always selects native precision. Its debug builder rejects this mode below SM 6.2.
        auto supported = target;
        if (!supported.min_shader_model.at_least(6, 2)) supported.min_shader_model = luisa::dxil::ShaderModel::cs(6, 2);
        auto native = lc::dxil::compile_dxil_raster(plan, options, supported);
        auto& vs = native.vertex;
        auto& ps = native.fragment;
        for (auto stage : {Stage::vertex, Stage::fragment}) {
            for (const auto& d : (stage == Stage::vertex ? vs : ps).diagnostics) {
                result.Diagnostics.push_back({ConvertSeverity(d.severity), Phase(stage, d.stage), d.message});
            }
        }
        if (!native.succeeded()) {
            if (result.Diagnostics.empty()) error("dxil", "Incomplete DXIL raster pair.");
            return result;
        }
        out.Interface = plan.interface_layout(native.depth);
        out.Bindings = std::move(vs.properties);
        out.UsesBindlessBuffers = vs.use_buffer_bindless;
        out.UsesBindlessTextures2D = vs.use_tex2d_bindless;
        out.UsesBindlessTextures3D = vs.use_tex3d_bindless;
        auto& bin = luisa::get<RasterDxilBinary>(out.Binary);
        bin.VertexBytes = std::move(vs.dxil_container);
        bin.FragmentBytes = std::move(ps.dxil_container);
        bin.VertexHash = vs.shader_hash;
        bin.FragmentHash = ps.shader_hash;
        const auto& hash = plan.type_hash.to_binary();
        bin.ArgumentTypeHash = {hash.data0, hash.data1};
        bin.VertexModel = vs.shader_model;
        bin.FragmentModel = ps.shader_model;
        bin.ValidationWordCount = vs.validation_count;
        bin.CodegenAbiVersion = vs.codegen_abi_version;
        bin.RequiredFeatures = vs.required_target_features;
        bin.UsesBarycentrics = native.barycentrics;
        layoutError = Layout(out, plan, vs);
    }
    if (!layoutError.empty())
        error("abi", layoutError);
    else
        result.Artifact.emplace(std::move(out));
    return result;
}
}  // namespace

RasterCompileResult CompileRasterDxil(const MeshFormat& mesh, Function vertex, Function pixel, const ShaderOption& options, const lc::dxil::DxilTarget& target) {
    return CompileRaster(mesh, vertex, pixel, options, target);
}

RasterCompileResult CompileRasterSpirv(const MeshFormat& mesh, Function vertex, Function pixel, const ShaderOption& options, const SpirvTarget& target) {
    return CompileRaster(mesh, vertex, pixel, options, target);
}

}  // namespace luciora::shader_codegen
