#include <raynium/shader/spirv_reflection.h>

#include <algorithm>
#include <cstring>

#include <radray/logger.h>
#include <radray/scope_guard.h>
#include <spirv_reflect.h>

namespace raynium {
namespace {
std::optional<radray::gpu::BindingKind> BindingKind(const SpvReflectDescriptorBinding& input) {
    switch (input.descriptor_type) {
        case SPV_REFLECT_DESCRIPTOR_TYPE_UNIFORM_BUFFER: return radray::gpu::BindingKind::CBuffer;
        case SPV_REFLECT_DESCRIPTOR_TYPE_SAMPLED_IMAGE: return radray::gpu::BindingKind::Texture;
        case SPV_REFLECT_DESCRIPTOR_TYPE_SAMPLER: return radray::gpu::BindingKind::Sampler;
        case SPV_REFLECT_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: return radray::gpu::BindingKind::TypedBuffer;
        case SPV_REFLECT_DESCRIPTOR_TYPE_STORAGE_BUFFER:
            if ((input.decoration_flags & SPV_REFLECT_DECORATION_NON_WRITABLE) ||
                (input.block.member_count && (input.block.members[0].decoration_flags & SPV_REFLECT_DECORATION_NON_WRITABLE)))
                return radray::gpu::BindingKind::RawBuffer;
            break;
        default: break;
    }
    return {};
}

bool MergeBinding(const SpvReflectDescriptorBinding& input, radray::gpu::ShaderStage stage, radray::shader::ShaderPipelineLayoutDesc& layout,
                  radray::shader::ShaderVariantTargetInterfaceDesc& iface) {
    const auto kind = BindingKind(input);
    if (!kind || input.count != 1 || input.set >= 4) return false;
    const char* name = *kind == radray::gpu::BindingKind::CBuffer && input.type_description ? input.type_description->type_name : input.name;
    if (!name || !*name) return false;
    auto group = std::ranges::find(layout.Groups, input.set, &radray::shader::ShaderBindingGroupDesc::GroupSlot);
    if (group == layout.Groups.end()) {
        layout.Groups.push_back({radray::format("Group{}", input.set), input.set, {}});
        group = layout.Groups.end() - 1;
    }
    auto found = std::ranges::find_if(group->Bindings, [&](const auto& e) { return e.Binding.BindingId == input.binding; });
    if (found == group->Bindings.end()) {
        auto& added = group->Bindings.emplace_back();
        added.Name = name;
        added.Binding.BindingId = input.binding;
        added.Binding.Kind = *kind;
        if (*kind == radray::gpu::BindingKind::CBuffer) {
            added.BufferByteSize = input.block.padded_size;
            added.TypeIndex = uint32_t(layout.Types.size());
            if (input.block.member_count != 1 || !added.BufferByteSize || added.BufferByteSize % 16) return false;
            const auto& raw = input.block.members[0];
            if (raw.offset || raw.array.dims_count != 1 || raw.array.stride != 16 || raw.array.dims[0] != added.BufferByteSize / 16 ||
                raw.numeric.scalar.width != 32 || raw.numeric.scalar.signedness || raw.numeric.vector.component_count != 4 ||
                !raw.type_description || !(raw.type_description->type_flags & SPV_REFLECT_TYPE_FLAG_INT))
                return false;
            layout.Types.push_back({.Name = name, .Size = added.BufferByteSize, .ElementSize = added.BufferByteSize});
            layout.Types.push_back({.Name = raw.name ? raw.name : "raw",
                                    .ParentIndex = added.TypeIndex,
                                    .Kind = radray::shader::ShaderTypeKind::Array,
                                    .ElementKind = radray::shader::ShaderTypeKind::Vector,
                                    .ElementCount = raw.array.dims[0],
                                    .Size = added.BufferByteSize,
                                    .ElementSize = 16,
                                    .Stride = 16,
                                    .ScalarKind = radray::shader::ShaderScalarKind::UnsignedInteger,
                                    .RowCount = 1,
                                    .ColumnCount = 4});
        }
        found = group->Bindings.end() - 1;
    }
    if (found->Name != name || found->Binding.Kind != *kind || found->Binding.Count != input.count ||
        (*kind == radray::gpu::BindingKind::CBuffer && found->BufferByteSize != input.block.padded_size))
        return false;
    found->Binding.Vulkan = radray::gpu::VulkanBindingDescriptor{input.set, input.binding};
    found->Binding.Stages |= stage;
    radray::shader::ShaderBindingReference ref{input.set, input.binding};
    if (std::ranges::find(iface.ActiveBindings, ref) == iface.ActiveBindings.end()) iface.ActiveBindings.push_back(ref);
    return true;
}
}  // namespace

bool MergeSpirvStage(std::span<const radray::byte> bytes, radray::shader::ShaderStage stage, radray::shader::ShaderFamilyLayoutDesc& family,
                     radray::string& entryName) {
    if (bytes.size() < 20 || bytes.size() % 4 || family.Variants.size() != 1) return false;
    radray::vector<uint32_t> words(bytes.size() / 4);
    std::memcpy(words.data(), bytes.data(), bytes.size());
    if (words[0] != SpvMagicNumber || words[1] < 0x10000 || words[1] > 0x10500 || !words[3] || words[3] > 0x3fffff || words[4]) return false;
    for (size_t i = 5; i < words.size();) {
        const size_t count = words[i] >> 16;
        if (!count || count > words.size() - i) return false;
        i += count;
    }
    SpvReflectShaderModule module{};
    if (spvReflectCreateShaderModule(bytes.size(), words.data(), &module) != SPV_REFLECT_RESULT_SUCCESS) return false;
    auto release = radray::MakeScopeGuard([&]() noexcept { spvReflectDestroyShaderModule(&module); });
    const bool vertex = stage == radray::shader::ShaderStage::Vertex;
    if (module.entry_point_count != 1) return false;
    const auto& entry = module.entry_points[0];
    if (!entry.name || !*entry.name || entry.spirv_execution_model != (vertex ? SpvExecutionModelVertex : SpvExecutionModelFragment))
        return false;
    entryName = entry.name;
    auto& target = family.Variants[0].SPIRV;
    if (!target) target.emplace();
    const auto stages = vertex ? radray::gpu::ShaderStage::Vertex : radray::gpu::ShaderStage::Pixel;
    target->Stages |= stages;
    if (vertex) {
        for (auto* arg : std::span(entry.input_variables, entry.input_variable_count)) {
            if (arg->decoration_flags & SPV_REFLECT_DECORATION_BUILT_IN) continue;
            if (!arg->type_description || arg->member_count || arg->array.dims_count || arg->numeric.matrix.column_count ||
                arg->numeric.scalar.width != 32 || arg->location == UINT32_MAX)
                return false;
            const auto flags = arg->type_description->type_flags;
            auto kind = radray::shader::ShaderVertexComponentType::Float;
            if (flags & SPV_REFLECT_TYPE_FLAG_INT)
                kind = arg->numeric.scalar.signedness ? radray::shader::ShaderVertexComponentType::SignedInteger
                                                      : radray::shader::ShaderVertexComponentType::UnsignedInteger;
            else if (!(flags & SPV_REFLECT_TYPE_FLAG_FLOAT))
                return false;
            target->VertexInputs.push_back({"TEXCOORD", arg->location, arg->location, kind, std::max(1u, arg->numeric.vector.component_count)});
        }
        std::ranges::sort(target->VertexInputs, {}, &radray::shader::ShaderVertexAttributeSignatureDesc::Location);
    }
    auto& layout = family.SharedLayout;
    for (const auto& b : std::span(module.descriptor_bindings, module.descriptor_binding_count)) {
        if (!b.accessed) continue;
        if (!MergeBinding(b, stages, layout, *target)) {
            RADRAY_ERR_LOG("Incompatible SPIR-V resource '{}' at set {} binding {}", b.name ? b.name : "", b.set, b.binding);
            return false;
        }
    }
    for (auto id : std::span(entry.used_push_constants, entry.used_push_constant_count)) {
        auto blocks = std::span(module.push_constant_blocks, module.push_constant_block_count);
        auto p = std::ranges::find(blocks, id, &SpvReflectBlockVariable::spirv_id);
        if (p == blocks.end() || !p->type_description || !p->type_description->type_name || p->offset || !p->size || p->size > 128) return false;
        auto& pushes = layout.PushConstants;
        if (pushes.empty()) pushes.push_back({p->type_description->type_name, {.PushId = 0, .Size = p->size}, {}});
        if (pushes.size() != 1 || pushes[0].Name != p->type_description->type_name || pushes[0].Push.Size != p->size) return false;
        pushes[0].Push.Vulkan = radray::gpu::PushConstantDescriptor::VulkanLocation{0};
        pushes[0].Push.Stages |= stages;
        if (target->ActivePushConstants.empty()) target->ActivePushConstants.push_back(pushes[0].Push.PushId);
    }
    return true;
}
}  // namespace raynium
