#include "compiler/luisa_dsl_compile.h"

#include <luisa/core/logging.h>
#include <luisa_codegen/argument_block_layout.h>
#include <luisa_codegen/dxil/dxil_codegen/entry.h>
#include <luisa_codegen/dxil/dxil_codegen/raster.h>
#include <luisa_codegen/dxil/dxil_codegen/target.h>
#include <luisa_codegen/shader_abi/raster_plan.h>
#include <luisa_codegen/shader_abi/shader_property.h>
#include <luisa_codegen/spirv/spirv_codegen/entry.h>
#include <luisa_codegen/spirv/spirv_codegen/kernel_argument_role.h>
#include <luisa_codegen/spirv/spirv_codegen/raster.h>
#include <luisa_codegen/spirv/spirv_codegen/target_features.h>
#include <luisa_codegen/storage_buffer_metadata.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <string>
#include <vector>

namespace luciora::compiler {
namespace {

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
std::atomic<bool> gLuisaLogLevelConfigured{false};

void ApplyLuisaLogLevel(LuisaLogLevel minLevel) noexcept {
    switch (minLevel) {
        case LuisaLogLevel::Verbose: luisa::log_level_verbose(); break;
        case LuisaLogLevel::Info: luisa::log_level_info(); break;
        case LuisaLogLevel::Warn: luisa::log_level_warning(); break;
        case LuisaLogLevel::Error: luisa::log_level_error(); break;
    }
}

void EnsureDefaultLuisaLogLevel() noexcept {
    bool expected = false;
    if (gLuisaLogLevelConfigured.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        // Upstream LUISA_CUSTOM_LOGGER defaults to debug in Release builds; clamp to Warn/Info.
#ifdef NDEBUG
        ApplyLuisaLogLevel(LuisaLogLevel::Warn);
#else
        ApplyLuisaLogLevel(LuisaLogLevel::Info);
#endif
    }
}

static_assert(sizeof(LuisaSpirvBufferMetadata) == sizeof(lc::StorageBufferMetadata));
static_assert(alignof(LuisaSpirvBufferMetadata) == alignof(lc::StorageBufferMetadata));
static_assert(offsetof(LuisaSpirvBufferMetadata, DescriptorBiasBytes) == offsetof(lc::StorageBufferMetadata, descriptor_bias_bytes));
static_assert(offsetof(LuisaSpirvBufferMetadata, LogicalSizeBytes) == offsetof(lc::StorageBufferMetadata, logical_size_bytes));
static_assert(offsetof(LuisaSpirvBufferMetadata, DeviceAddress) == offsetof(lc::StorageBufferMetadata, device_address));
static_assert(offsetof(LuisaSpirvBufferMetadata, TypedDescriptorIndex) == offsetof(lc::StorageBufferMetadata, typed_descriptor_index));

uint32_t NormalizeWaveLaneCount(uint32_t raw, uint32_t fallback) noexcept {
    if (raw == 0u) return fallback;
    if (raw < 4u) return 4u;
    if (raw > 128u) return 128u;
    uint32_t lanes = 4u;
    while ((lanes << 1u) <= raw && lanes < 128u) {
        lanes <<= 1u;
    }
    return lanes;
}

lc::dxil::DxilTarget BuildDxilTarget(const LuisaTargetConfig& config) noexcept {
    lc::dxil::DxilTarget target{};
    const uint32_t rawSm = config.MaxShaderModel;
    uint32_t minor = 5u;
    if (rawSm >= 0x66u) {
        minor = 6u;
    } else if (rawSm >= 0x60u) {
        minor = rawSm & 0x0fu;
    }
    target.max_shader_model = luisa::dxil::ShaderModel::cs(6u, minor);
    target.min_shader_model = luisa::dxil::ShaderModel::cs(6u, std::min(minor, 5u));
    target.enable_bindless = config.DescriptorIndexing;
    target.enable_ray_query = false;
    target.enable_wave_ops = config.WaveOps;
    target.wave_lane_count_min = NormalizeWaveLaneCount(config.MinWaveLanes, 32u);
    target.wave_lane_count_max = NormalizeWaveLaneCount(config.MaxWaveLanes, 32u);
    if (target.wave_lane_count_min > target.wave_lane_count_max) {
        target.wave_lane_count_max = target.wave_lane_count_min;
    }
    target.emulate_8bit = true;
    target.use_fallback_rtx = false;
    target.enable_int64_atomics = target.max_shader_model.at_least(6u, 6u) && config.ShaderBufferInt64Atomics;
    target.enable_int64_group_shared_atomics =
        target.enable_int64_atomics && config.ShaderSharedInt64Atomics;
    target.enable_ser = false;
    target.validator_major = 1u;
    target.validator_minor = 7u;
    return target;
}

lc::spirv::SpirvTargetFeatures BuildSpirvTarget(const LuisaTargetConfig& config) noexcept {
    lc::spirv::SpirvTargetFeatures features{};
    features.sampler_anisotropy = config.SamplerAnisotropy;
    features.shader_demote_to_helper_invocation = config.ShaderDemoteToHelperInvocation;
    features.shader_float16 = config.ShaderFloat16;
    features.shader_int16 = config.ShaderInt16;
    features.shader_int8 = config.ShaderInt8;
    features.shader_int64 = config.ShaderInt64;
    features.storage_buffer_16bit_access = config.StorageBuffer16BitAccess;
    features.storage_buffer_8bit_access = config.StorageBuffer8BitAccess;
    features.shader_buffer_int64_atomics = config.ShaderBufferInt64Atomics;
    features.shader_shared_int64_atomics = config.ShaderSharedInt64Atomics;
    features.subgroup_basic = config.SubgroupBasic;
    features.subgroup_vote = config.SubgroupVote;
    features.subgroup_arithmetic = config.SubgroupArithmetic;
    features.subgroup_ballot = config.SubgroupBallot;
    features.subgroup_shuffle = config.SubgroupShuffle;
    features.descriptor_indexing = config.DescriptorIndexing;
    features.runtime_descriptor_array = config.DescriptorIndexing;
    features.descriptor_binding_partially_bound = config.DescriptorIndexing;
    features.descriptor_binding_sampled_image_update_after_bind = config.DescriptorIndexing;
    features.descriptor_binding_storage_buffer_update_after_bind = config.DescriptorIndexing;
    features.sampled_image_array_dynamic_indexing = config.DescriptorIndexing;
    features.sampled_image_array_non_uniform_indexing = config.DescriptorIndexing;
    features.storage_buffer_array_dynamic_indexing = config.DescriptorIndexing;
    features.storage_buffer_array_non_uniform_indexing = config.DescriptorIndexing;
    features.vertex_pipeline_stores_and_atomics = config.VertexStoresAndAtomics;
    features.fragment_stores_and_atomics = config.FragmentStoresAndAtomics;
    features.storage_image_write_without_format = config.StorageImageWriteWithoutFormat;
    return features;
}

luisa::compute::ShaderOption DefaultShaderOption() noexcept {
    luisa::compute::ShaderOption option{};
    option.enable_cache = false;
    option.enable_fast_math = true;
    option.enable_debug_info = false;
    option.compile_only = false;
    return option;
}

bool HasUsage(luisa::compute::Usage usage, luisa::compute::Usage flag) noexcept {
    return (luisa::to_underlying(usage) & luisa::to_underlying(flag)) != 0u;
}

LuisaChannelKind VertexScalarKind(const luisa::compute::Type* element) noexcept {
    if (element->is_int32()) return LuisaChannelKind::Int;
    if (element->is_uint32()) return LuisaChannelKind::Uint;
    return LuisaChannelKind::Float;
}

bool PopulateRasterInterface(const lc::raster::Plan& plan, LuisaCompiledArtifact& out, std::string& error) {
    out.ColorCount = static_cast<uint8_t>(plan.colors.size());
    out.ColorNumericClasses.fill(0u);
    for (size_t i = 0; i < plan.colors.size(); ++i) {
        out.ColorNumericClasses[i] = static_cast<uint8_t>(lc::raster::color_class(plan.colors[i]));
    }
    lc::raster::VertexInputs inputs{};
    const auto* vertexType = plan.vertex.arguments().front().type();
    if (const auto reason = inputs.map(plan.mesh, vertexType); !reason.empty()) {
        error = std::string{reason.data(), reason.size()};
        return false;
    }
    out.VertexInputs.clear();
    if (inputs.explicit_fields) {
        const auto members = vertexType->members();
        for (uint32_t semantic = 0; semantic < inputs.fields.size(); ++semantic) {
            const uint32_t field = inputs.fields[semantic];
            if (field == UINT32_MAX) continue;
            const auto* member = members[field];
            const auto* element = member->is_vector() ? member->element() : member;
            const uint8_t width = static_cast<uint8_t>(member->is_vector() ? member->dimension() : 1u);
            out.VertexInputs.push_back(LuisaVertexInputAttr{semantic, VertexScalarKind(element), width});
        }
    } else {
        for (const auto& attr : plan.mesh.inputs()) {
            const auto* element = attr.element();
            out.VertexInputs.push_back(LuisaVertexInputAttr{
                static_cast<uint32_t>(attr.semantic),
                VertexScalarKind(element),
                static_cast<uint8_t>(attr.channels())});
        }
    }
    return true;
}

struct RootInfo {
    const luisa::compute::Type* Type{nullptr};
    luisa::compute::Usage Usage{luisa::compute::Usage::NONE};
    lc::spirv::SpirvKernelArgumentRoleMask SpirvRole{lc::spirv::kernel_argument_role::none};
};

bool CheckParamMatchesRoot(size_t index,
                           const LuisaParamSpec& spec,
                           const RootInfo& root,
                           std::string& error) {
    if (!root.Type) {
        error = "root argument " + std::to_string(index) + " has null Luisa type";
        return false;
    }
    const bool writes = HasUsage(root.Usage, luisa::compute::Usage::WRITE);
    switch (spec.Kind) {
        case LuisaParamKind::Value:
            if (root.Type->is_resource() || root.Type->is_custom()) {
                error = "value parameter " + std::to_string(index) + " mapped to a resource";
                return false;
            }
            if (root.Type->size() != spec.ByteSize) {
                error = "value parameter " + std::to_string(index) + " size mismatch between host struct and Luisa AST";
                return false;
            }
            return true;
        case LuisaParamKind::ByteBuffer:
        case LuisaParamKind::RWByteBuffer:
            if (!root.Type->is_buffer() || root.Type->element() != nullptr) {
                error = "byte buffer parameter " + std::to_string(index) + " is not a Luisa ByteBuffer";
                return false;
            }
            if (!spec.Writable && writes) {
                error = "read-only ByteBuffer parameter " + std::to_string(index) + " is written by shader";
                return false;
            }
            return true;
        case LuisaParamKind::Buffer:
        case LuisaParamKind::RWBuffer:
            if (!root.Type->is_buffer() || root.Type->element() == nullptr ||
                root.Type->element()->size() != spec.ByteSize) {
                error = "typed buffer parameter " + std::to_string(index) + " element layout mismatch";
                return false;
            }
            if (!spec.Writable && writes) {
                error = "read-only Buffer parameter " + std::to_string(index) + " is written by shader";
                return false;
            }
            return true;
        case LuisaParamKind::Image2D:
        case LuisaParamKind::RWImage2D:
        case LuisaParamKind::Volume3D:
        case LuisaParamKind::RWVolume3D: {
            const bool is3D = spec.Kind == LuisaParamKind::Volume3D || spec.Kind == LuisaParamKind::RWVolume3D;
            const uint32_t expectedDim = is3D ? 3u : 2u;
            if (!root.Type->is_texture() || root.Type->dimension() != expectedDim || root.Type->element() == nullptr) {
                error = "image parameter " + std::to_string(index) +
                        (is3D ? " is not a 3D Luisa Volume" : " is not a 2D Luisa Image");
                return false;
            }
            const auto* element = root.Type->element();
            const LuisaChannelKind actual = element->is_float32()  ? LuisaChannelKind::Float
                                            : element->is_int32()  ? LuisaChannelKind::Int
                                            : element->is_uint32() ? LuisaChannelKind::Uint
                                                                   : LuisaChannelKind::None;
            if (actual != spec.Channel) {
                error = "image parameter " + std::to_string(index) + " channel type mismatch";
                return false;
            }
            if (!spec.Writable && writes) {
                error = (is3D ? "read-only Volume3D parameter " : "read-only Image2D parameter ") +
                        std::to_string(index) + " is written by shader";
                return false;
            }
            return true;
        }
        case LuisaParamKind::BindlessArray:
            if (!root.Type->is_bindless_array()) {
                error = "bindless parameter " + std::to_string(index) + " is not a Luisa BindlessArray";
                return false;
            }
            if (writes) {
                error = "BindlessArray parameter " + std::to_string(index) + " must be read-only";
                return false;
            }
            return true;
    }
    return false;
}

bool BuildDxilArtifactLayout(const LuisaTargetConfig& target,
                             LuisaArtifactKind kind,
                             std::span<const LuisaParamSpec> specs,
                             std::span<const RootInfo> roots,
                             const vstd::vector<lc::shader_abi::Property>& properties,
                             uint32_t validationCount,
                             bool useBufferBindless,
                             bool useTex2DBindless,
                             bool useTex3DBindless,
                             LuisaCompiledArtifact& out,
                             std::string& error) {
    if (specs.size() != roots.size()) {
        error = "signature parameter count does not match compiled DXIL root count";
        return false;
    }
    out.Kind = kind;
    out.D3D12 = true;
    out.GlobalIsRawBuffer = (kind == LuisaArtifactKind::Raster);
    out.PushConstantBytes = 16u;
    out.MetadataCount = 0u;
    out.ValidationWordCount = validationCount;
    out.PushBiasWordOffset = 0u;
    out.PushBiasWordCount = 0u;
    out.GlobalBindingId = kLuisaInvalidIndex;
    out.ConstantUboBindingId = kLuisaInvalidIndex;
    out.BindlessBufferHeapSpace = kLuisaInvalidIndex;
    out.BindlessTex2DHeapSpace = kLuisaInvalidIndex;
    out.BindlessTex3DHeapSpace = kLuisaInvalidIndex;
    out.Group0Bindings.clear();
    out.Params.clear();
    out.Params.reserve(specs.size());

    lc::ArgumentBlockLayout layout;
    std::vector<uint32_t> valueOffsets(specs.size(), 0u);
    uint32_t resourceCount = 0u;
    for (size_t i = 0; i < specs.size(); ++i) {
        if (!CheckParamMatchesRoot(i, specs[i], roots[i], error)) return false;
        if (specs[i].Kind == LuisaParamKind::Value) {
            size_t offset = 0u;
            if (!layout.append(roots[i].Type->size(), roots[i].Type->alignment(), offset)) {
                error = std::string{"DXIL argument block layout failed: "} +
                        lc::argument_block_layout_status_name(layout.status());
                return false;
            }
            valueOffsets[i] = static_cast<uint32_t>(offset);
        } else {
            ++resourceCount;
        }
    }
    if (validationCount != 0u && validationCount != resourceCount) {
        error = "DXIL validation trailer count does not match resource parameter count";
        return false;
    }
    lc::ArgumentBlockTrailerPlacement trailer{};
    if (!layout.append_trailers(
            lc::ArgumentBlockTrailerLayout{
                .validation_count = validationCount,
                .validation_stride = sizeof(uint32_t),
                .validation_alignment = alignof(uint32_t),
                .word_alignment = sizeof(uint32_t)},
            trailer)) {
        error = std::string{"DXIL trailer layout failed: "} +
                lc::argument_block_layout_status_name(layout.status());
        return false;
    }
    out.GlobalBlockBytes = static_cast<uint32_t>(trailer.final_size);
    out.TrailerOffsetBytes = static_cast<uint32_t>(trailer.validation_offset);

    size_t propCursor = 0u;
    if (properties.size() < 2u ||
        properties[0].type != lc::shader_abi::ShaderVariableType::ConstantValue ||
        properties[1].type != lc::shader_abi::ShaderVariableType::SamplerHeap) {
        error = "unexpected DXIL property prefix";
        return false;
    }
    // Upstream DXIL encodes the root-constant DWORD count in `space_index` (4 DWORDs = 16B).
    out.PushConstantBytes = properties[0].space_index * 4u;
    out.HasSamplerHeap = true;
    propCursor = 2u;

    const auto addGroup0Binding = [&](LuisaBindingRole role, const lc::shader_abi::Property& prop, uint32_t stride) {
        const uint32_t id = static_cast<uint32_t>(out.Group0Bindings.size());
        out.Group0Bindings.push_back(LuisaBindingSlot{id, role, prop.register_index, prop.space_index, stride});
        return id;
    };

    if (out.GlobalBlockBytes > 0u) {
        if (propCursor >= properties.size() ||
            properties[propCursor].type != lc::shader_abi::ShaderVariableType::StructuredBuffer ||
            properties[propCursor].space_index != 0u || properties[propCursor].register_index != 0u) {
            error = "missing DXIL _Global property at t0, space0";
            return false;
        }
        const auto role = out.GlobalIsRawBuffer ? LuisaBindingRole::RawBuffer : LuisaBindingRole::StructuredBuffer;
        const uint32_t stride = out.GlobalIsRawBuffer ? 0u : out.GlobalBlockBytes;
        out.GlobalBindingId = addGroup0Binding(role, properties[propCursor++], stride);
    }

    const auto consumeDxilBindlessHeap = [&](bool used,
                                             lc::shader_abi::ShaderVariableType expectedType,
                                             uint32_t& outSpace,
                                             std::string_view label) {
        if (!used) return true;
        if (propCursor >= properties.size()) {
            error = "missing DXIL global bindless heap property for " + std::string{label};
            return false;
        }
        const auto& prop = properties[propCursor++];
        if (prop.type != expectedType || prop.register_index != 0u || prop.space_index == 0u ||
            prop.array_size != std::numeric_limits<uint32_t>::max()) {
            error = "unexpected DXIL global bindless heap property for " + std::string{label};
            return false;
        }
        outSpace = prop.space_index;
        return true;
    };
    if (!consumeDxilBindlessHeap(useBufferBindless, lc::shader_abi::ShaderVariableType::SRVBufferHeap,
                                 out.BindlessBufferHeapSpace, "buffer") ||
        !consumeDxilBindlessHeap(useTex2DBindless, lc::shader_abi::ShaderVariableType::SRVTextureHeap,
                                 out.BindlessTex2DHeapSpace, "tex2d") ||
        !consumeDxilBindlessHeap(useTex3DBindless, lc::shader_abi::ShaderVariableType::SRVTextureHeap,
                                 out.BindlessTex3DHeapSpace, "tex3d")) {
        return false;
    }

    const bool oneByteIsStructured = BuildDxilTarget(target).max_shader_model.at_least(6u, 9u);
    uint32_t trailerIndex = 0u;
    for (size_t i = 0; i < specs.size(); ++i) {
        const auto& spec = specs[i];
        const auto& root = roots[i];
        LuisaParamPlacement placement{};
        placement.Kind = spec.Kind;
        placement.Channel = spec.Channel;
        placement.ByteSize = spec.ByteSize;
        placement.ShaderReads = HasUsage(root.Usage, luisa::compute::Usage::READ);
        placement.ShaderWrites = HasUsage(root.Usage, luisa::compute::Usage::WRITE);

        if (spec.Kind == LuisaParamKind::Value) {
            placement.GlobalByteOffset = valueOffsets[i];
            out.Params.push_back(placement);
            continue;
        }
        if (validationCount > 0u) {
            placement.TrailerIndex = trailerIndex++;
        }
        if (spec.Kind == LuisaParamKind::BindlessArray) {
            if (propCursor >= properties.size() ||
                properties[propCursor].type != lc::shader_abi::ShaderVariableType::StructuredBuffer ||
                properties[propCursor].space_index != 0u || properties[propCursor].array_size != 1u) {
                error = "DXIL bindless slot-table property mismatch for parameter " + std::to_string(i);
                return false;
            }
            placement.ReadBindingId = addGroup0Binding(LuisaBindingRole::StructuredBuffer, properties[propCursor++], 4u);
        } else if (spec.Kind == LuisaParamKind::ByteBuffer || spec.Kind == LuisaParamKind::RWByteBuffer ||
                   spec.Kind == LuisaParamKind::Buffer || spec.Kind == LuisaParamKind::RWBuffer) {
            if (propCursor >= properties.size()) {
                error = "DXIL property list ended before buffer parameter " + std::to_string(i);
                return false;
            }
            const auto& prop = properties[propCursor++];
            const bool writable = placement.ShaderWrites;
            const auto expectedType = writable ? lc::shader_abi::ShaderVariableType::RWStructuredBuffer
                                               : lc::shader_abi::ShaderVariableType::StructuredBuffer;
            if (prop.type != expectedType || prop.space_index != 0u || prop.array_size != 1u) {
                error = "DXIL buffer property mismatch for parameter " + std::to_string(i);
                return false;
            }
            const auto* element = root.Type->element();
            const bool oneByte = element != nullptr && element->size() == 1u;
            const bool raw = element == nullptr || (oneByte && !oneByteIsStructured);
            const uint32_t stride = element == nullptr ? 0u
                                    : oneByte          ? (oneByteIsStructured ? 1u : 0u)
                                                       : static_cast<uint32_t>(element->size());
            const auto role = raw ? (writable ? LuisaBindingRole::RWRawBuffer : LuisaBindingRole::RawBuffer)
                                  : (writable ? LuisaBindingRole::RWStructuredBuffer : LuisaBindingRole::StructuredBuffer);
            const uint32_t bindingId = addGroup0Binding(role, prop, stride);
            if (writable) {
                placement.WriteBindingId = bindingId;
                if (placement.ShaderReads) placement.ReadBindingId = bindingId;
            } else {
                placement.ReadBindingId = bindingId;
            }
        } else {
            const bool is3D = spec.Kind == LuisaParamKind::Volume3D || spec.Kind == LuisaParamKind::RWVolume3D;
            bool readable = placement.ShaderReads;
            const bool writable = placement.ShaderWrites;
            if (!readable && !writable) readable = true;
            if (readable) {
                if (propCursor >= properties.size() ||
                    properties[propCursor].type != lc::shader_abi::ShaderVariableType::SRVTextureHeap ||
                    properties[propCursor].space_index != 0u || properties[propCursor].array_size != 1u) {
                    error = "DXIL texture SRV property mismatch for parameter " + std::to_string(i);
                    return false;
                }
                placement.ReadBindingId = addGroup0Binding(
                    is3D ? LuisaBindingRole::Texture3D : LuisaBindingRole::Texture2D,
                    properties[propCursor++], 0u);
            }
            if (writable) {
                if (propCursor >= properties.size() ||
                    properties[propCursor].type != lc::shader_abi::ShaderVariableType::UAVTextureHeap ||
                    properties[propCursor].space_index != 0u || properties[propCursor].array_size != 1u) {
                    error = "DXIL texture UAV property mismatch for parameter " + std::to_string(i);
                    return false;
                }
                placement.WriteBindingId = addGroup0Binding(
                    is3D ? LuisaBindingRole::RWTexture3D : LuisaBindingRole::RWTexture2D,
                    properties[propCursor++], 0u);
            }
        }
        out.Params.push_back(placement);
    }
    if (propCursor != properties.size()) {
        error = "DXIL shader emitted unsupported trailing properties (bindless or printer resources)";
        return false;
    }
    return out.ValidateLayout(&error);
}

bool BuildSpirvArtifactLayout(LuisaArtifactKind kind,
                              std::span<const LuisaParamSpec> specs,
                              std::span<const RootInfo> roots,
                              const lc::spirv::SpirvResult& abi,
                              LuisaCompiledArtifact& out,
                              std::string& error) {
    if (specs.size() != roots.size()) {
        error = "signature parameter count does not match compiled SPIR-V root count";
        return false;
    }
    if (!abi.printers.empty()) {
        error = "SPIR-V shader requires unsupported printer descriptors";
        return false;
    }
    out.Kind = kind;
    out.D3D12 = false;
    out.GlobalIsRawBuffer = true;
    out.PushConstantBytes = abi.push_constant_size;
    out.ValidationWordCount = 0u;
    out.PushBiasWordOffset = 0u;
    out.PushBiasWordCount = 0u;
    out.GlobalBindingId = kLuisaInvalidIndex;
    out.ConstantUboBindingId = kLuisaInvalidIndex;
    out.BindlessBufferHeapSpace = kLuisaInvalidIndex;
    out.BindlessTex2DHeapSpace = kLuisaInvalidIndex;
    out.BindlessTex3DHeapSpace = kLuisaInvalidIndex;
    out.Group0Bindings.clear();
    out.Params.clear();
    out.Params.reserve(specs.size());

    lc::ArgumentBlockLayout layout;
    std::vector<uint32_t> valueOffsets(specs.size(), 0u);
    uint32_t metadataCount = 0u;
    for (size_t i = 0; i < specs.size(); ++i) {
        if (!CheckParamMatchesRoot(i, specs[i], roots[i], error)) return false;
        if (specs[i].Kind == LuisaParamKind::Value) {
            size_t offset = 0u;
            if (!layout.append(roots[i].Type->size(), roots[i].Type->alignment(), offset)) {
                error = std::string{"SPIR-V argument block layout failed: "} +
                        lc::argument_block_layout_status_name(layout.status());
                return false;
            }
            valueOffsets[i] = static_cast<uint32_t>(offset);
        } else if (specs[i].Kind != LuisaParamKind::BindlessArray) {
            ++metadataCount;
        }
    }
    lc::ArgumentBlockTrailerPlacement trailer{};
    if (!layout.append_trailers(
            lc::ArgumentBlockTrailerLayout{
                .metadata_count = metadataCount,
                .metadata_stride = sizeof(lc::StorageBufferMetadata),
                .metadata_alignment = alignof(lc::StorageBufferMetadata),
                .word_alignment = sizeof(uint32_t)},
            trailer)) {
        error = std::string{"SPIR-V trailer layout failed: "} +
                lc::argument_block_layout_status_name(layout.status());
        return false;
    }
    out.MetadataCount = metadataCount;
    out.GlobalBlockBytes = static_cast<uint32_t>(trailer.final_size);
    out.TrailerOffsetBytes = static_cast<uint32_t>(trailer.metadata_offset);
    if (kind == LuisaArtifactKind::Compute && abi.push_constant_size > 32u) {
        out.PushBiasWordOffset = 32u;
        out.PushBiasWordCount = (abi.push_constant_size - 32u) / 4u;
    }

    const auto& properties = abi.properties;
    size_t propCursor = 0u;
    if (properties.empty() ||
        properties[0].type != lc::shader_abi::ShaderVariableType::SamplerHeap ||
        properties[0].space_index != 1u || properties[0].register_index != 0u) {
        error = "unexpected SPIR-V property prefix (missing SamplerHeap at set 1, binding 0)";
        return false;
    }
    out.HasSamplerHeap = true;
    propCursor = 1u;

    const auto addGroup0Binding = [&](LuisaBindingRole role, const lc::shader_abi::Property& prop) {
        const uint32_t id = static_cast<uint32_t>(out.Group0Bindings.size());
        out.Group0Bindings.push_back(LuisaBindingSlot{id, role, prop.register_index, prop.space_index, 0u});
        return id;
    };

    if (out.GlobalBlockBytes > 0u) {
        if (propCursor >= properties.size() ||
            properties[propCursor].type != lc::shader_abi::ShaderVariableType::StructuredBuffer ||
            properties[propCursor].space_index != 0u || properties[propCursor].register_index != 0u) {
            error = "missing SPIR-V _Global property at set 0, binding 0";
            return false;
        }
        out.GlobalBindingId = addGroup0Binding(LuisaBindingRole::RawBuffer, properties[propCursor++]);
    }

    if (!abi.constant_ubo_data.empty()) {
        if (propCursor >= properties.size() ||
            properties[propCursor].type != lc::shader_abi::ShaderVariableType::ConstantBuffer ||
            properties[propCursor].space_index != 0u || properties[propCursor].array_size != 1u) {
            error = "missing SPIR-V _constant_ubo property";
            return false;
        }
        out.ConstantUboBindingId = addGroup0Binding(LuisaBindingRole::ConstantBuffer, properties[propCursor++]);
        out.ConstantUboData.assign(abi.constant_ubo_data.begin(), abi.constant_ubo_data.end());
    } else {
        out.ConstantUboData.clear();
    }

    const auto consumeSpirvBindlessHeap = [&](bool used,
                                              lc::shader_abi::ShaderVariableType expectedType,
                                              uint32_t& outSet,
                                              std::string_view label) {
        if (!used) return true;
        if (propCursor >= properties.size()) {
            error = "missing SPIR-V global bindless heap property for " + std::string{label};
            return false;
        }
        const auto& prop = properties[propCursor++];
        if (prop.type != expectedType || prop.register_index != 0u || prop.space_index < 2u ||
            prop.array_size != std::numeric_limits<uint32_t>::max()) {
            error = "unexpected SPIR-V global bindless heap property for " + std::string{label};
            return false;
        }
        outSet = prop.space_index;
        return true;
    };
    if (!consumeSpirvBindlessHeap(abi.useBufferBindless, lc::shader_abi::ShaderVariableType::SRVBufferHeap,
                                  out.BindlessBufferHeapSpace, "buffer") ||
        !consumeSpirvBindlessHeap(abi.useTex2DBindless, lc::shader_abi::ShaderVariableType::SRVTextureHeap,
                                  out.BindlessTex2DHeapSpace, "tex2d") ||
        !consumeSpirvBindlessHeap(abi.useTex3DBindless, lc::shader_abi::ShaderVariableType::SRVTextureHeap,
                                  out.BindlessTex3DHeapSpace, "tex3d")) {
        return false;
    }

    uint32_t metadataIndex = 0u;
    for (size_t i = 0; i < specs.size(); ++i) {
        const auto& spec = specs[i];
        const auto& root = roots[i];
        LuisaParamPlacement placement{};
        placement.Kind = spec.Kind;
        placement.Channel = spec.Channel;
        placement.ByteSize = spec.ByteSize;
        placement.ShaderReads = HasUsage(root.Usage, luisa::compute::Usage::READ);
        placement.ShaderWrites = HasUsage(root.Usage, luisa::compute::Usage::WRITE);
        placement.PushBiasUsesElements =
            (root.SpirvRole & lc::spirv::kernel_argument_role::buffer_push_bias_elements) != 0u;

        if (spec.Kind == LuisaParamKind::Value) {
            placement.GlobalByteOffset = valueOffsets[i];
            out.Params.push_back(placement);
            continue;
        }
        if (spec.Kind == LuisaParamKind::BindlessArray) {
            if (propCursor >= properties.size() ||
                properties[propCursor].type != lc::shader_abi::ShaderVariableType::StructuredBuffer ||
                properties[propCursor].space_index != 0u || properties[propCursor].array_size != 1u) {
                error = "SPIR-V bindless slot-table property mismatch for parameter " + std::to_string(i);
                return false;
            }
            placement.ReadBindingId = addGroup0Binding(LuisaBindingRole::RawBuffer, properties[propCursor++]);
            if (propCursor < properties.size() &&
                properties[propCursor].type == lc::shader_abi::ShaderVariableType::SPIRVBindlessBufferMetadata &&
                properties[propCursor].space_index == 0u && properties[propCursor].array_size == 1u) {
                placement.MetadataBindingId = addGroup0Binding(LuisaBindingRole::RawBuffer, properties[propCursor++]);
            }
            out.Params.push_back(placement);
            continue;
        }
        placement.TrailerIndex = metadataIndex++;
        if (spec.Kind == LuisaParamKind::ByteBuffer || spec.Kind == LuisaParamKind::RWByteBuffer ||
            spec.Kind == LuisaParamKind::Buffer || spec.Kind == LuisaParamKind::RWBuffer) {
            if (propCursor >= properties.size()) {
                error = "SPIR-V property list ended before buffer parameter " + std::to_string(i);
                return false;
            }
            const auto& prop = properties[propCursor++];
            const bool writable = placement.ShaderWrites;
            const auto expectedType = writable ? lc::shader_abi::ShaderVariableType::RWStructuredBuffer
                                               : lc::shader_abi::ShaderVariableType::StructuredBuffer;
            if (prop.type != expectedType || prop.space_index != 0u || prop.array_size != 1u) {
                error = "SPIR-V buffer property mismatch for parameter " + std::to_string(i);
                return false;
            }
            const auto role = writable ? LuisaBindingRole::RWRawBuffer : LuisaBindingRole::RawBuffer;
            const uint32_t bindingId = addGroup0Binding(role, prop);
            if (writable) {
                placement.WriteBindingId = bindingId;
                if (placement.ShaderReads) placement.ReadBindingId = bindingId;
            } else {
                placement.ReadBindingId = bindingId;
            }
        } else {
            const bool is3D = spec.Kind == LuisaParamKind::Volume3D || spec.Kind == LuisaParamKind::RWVolume3D;
            bool readable = placement.ShaderReads;
            const bool writable = placement.ShaderWrites;
            if (!readable && !writable) readable = true;
            if (readable) {
                if (propCursor >= properties.size() ||
                    properties[propCursor].type != lc::shader_abi::ShaderVariableType::SRVTextureHeap ||
                    properties[propCursor].space_index != 0u || properties[propCursor].array_size != 1u) {
                    error = "SPIR-V texture SRV property mismatch for parameter " + std::to_string(i);
                    return false;
                }
                placement.ReadBindingId = addGroup0Binding(
                    is3D ? LuisaBindingRole::Texture3D : LuisaBindingRole::Texture2D,
                    properties[propCursor++]);
            }
            if (writable) {
                if (propCursor >= properties.size() ||
                    properties[propCursor].type != lc::shader_abi::ShaderVariableType::UAVTextureHeap ||
                    properties[propCursor].space_index != 0u || properties[propCursor].array_size != 1u) {
                    error = "SPIR-V texture UAV property mismatch for parameter " + std::to_string(i);
                    return false;
                }
                placement.WriteBindingId = addGroup0Binding(
                    is3D ? LuisaBindingRole::RWTexture3D : LuisaBindingRole::RWTexture2D,
                    properties[propCursor++]);
            }
        }
        out.Params.push_back(placement);
    }
    if (propCursor != properties.size()) {
        error = "SPIR-V shader emitted unexpected trailing properties";
        return false;
    }
    return out.ValidateLayout(&error);
}

std::vector<std::byte> WordsToBytes(const std::vector<uint32_t>& words) {
    std::vector<std::byte> bytes(words.size() * sizeof(uint32_t));
    if (!bytes.empty()) {
        std::memcpy(bytes.data(), words.data(), bytes.size());
    }
    return bytes;
}

}  // namespace

void SetLuisaLogLevel(LuisaLogLevel minLevel) noexcept {
    gLuisaLogLevelConfigured.store(true, std::memory_order_release);
    ApplyLuisaLogLevel(minLevel);
}

bool CompileLuisaRasterFunctions(const LuisaTargetConfig& target,
                                 luisa::compute::Function vertex,
                                 luisa::compute::Function pixel,
                                 std::span<const LuisaParamSpec> expectedSpecs,
                                 LuisaCompiledArtifact& out,
                                 std::string& error) {
    EnsureDefaultLuisaLogLevel();
    const auto option = DefaultShaderOption();
    const auto plan = lc::raster::make_plan(luisa::compute::MeshFormat{}, vertex, pixel, option);
    if (!plan.diagnostic.empty()) {
        error = std::string{plan.diagnostic.data(), plan.diagnostic.size()};
        return false;
    }

    LuisaCompiledArtifact artifact{};
    if (!PopulateRasterInterface(plan, artifact, error)) return false;

    if (target.D3D12) {
        const auto dxTarget = BuildDxilTarget(target);
        const auto compiled = lc::dxil::compile_dxil_raster(plan, option, dxTarget);
        if (!compiled.succeeded()) {
            const auto vsDiag = compiled.vertex.format_diagnostics();
            const auto psDiag = compiled.fragment.format_diagnostics();
            error = std::string{vsDiag.data(), vsDiag.size()};
            if (!psDiag.empty()) {
                if (!error.empty()) error.push_back('\n');
                error.append(psDiag.data(), psDiag.size());
            }
            if (error.empty()) error = "upstream DXIL raster compilation failed";
            return false;
        }
        std::vector<RootInfo> roots;
        roots.reserve(plan.roots.size());
        for (size_t i = 0; i < plan.roots.size(); ++i) {
            const auto usage = i < compiled.vertex.argument_usages.size()
                                   ? compiled.vertex.argument_usages[i].second
                                   : plan.roots[i].usage;
            roots.push_back(RootInfo{plan.roots[i].type, usage, lc::spirv::kernel_argument_role::none});
        }
        artifact.PrimaryCode.assign(compiled.vertex.dxil_container.begin(), compiled.vertex.dxil_container.end());
        artifact.SecondaryCode.assign(compiled.fragment.dxil_container.begin(), compiled.fragment.dxil_container.end());
        artifact.ConstantUboData.clear();
        if (!BuildDxilArtifactLayout(target, LuisaArtifactKind::Raster, expectedSpecs, roots,
                                     compiled.vertex.properties, compiled.vertex.validation_count,
                                     compiled.vertex.use_buffer_bindless, compiled.vertex.use_tex2d_bindless,
                                     compiled.vertex.use_tex3d_bindless, artifact, error)) {
            return false;
        }
    } else {
        const auto spvTarget = BuildSpirvTarget(target);
        const auto compiled = lc::spirv::SpirvCodegenEntry::compile_raster(plan, option, spvTarget);
        if (!compiled.succeeded()) {
            error.clear();
            for (const auto& diag : compiled.diagnostics()) {
                if (!error.empty()) error.push_back('\n');
                error.append(diag.phase.data(), diag.phase.size());
                error.append(": ");
                error.append(diag.message.data(), diag.message.size());
            }
            if (error.empty()) error = "upstream SPIR-V raster compilation failed";
            return false;
        }
        const auto& abi = compiled.vertex();
        std::vector<RootInfo> roots;
        roots.reserve(plan.roots.size());
        for (size_t i = 0; i < plan.roots.size(); ++i) {
            const auto usage = i < abi.argument_usages.size() ? abi.argument_usages[i].second : plan.roots[i].usage;
            const auto role = i < abi.argument_roles.size() ? abi.argument_roles[i]
                                                            : lc::spirv::kernel_argument_role::none;
            roots.push_back(RootInfo{plan.roots[i].type, usage, role});
        }
        artifact.PrimaryCode = WordsToBytes(abi.spv_bin);
        artifact.SecondaryCode = WordsToBytes(compiled.fragment().spv_bin);
        if (!BuildSpirvArtifactLayout(LuisaArtifactKind::Raster, expectedSpecs, roots, abi, artifact, error)) {
            return false;
        }
    }
    out = std::move(artifact);
    return true;
}

bool CompileLuisaComputeFunction(const LuisaTargetConfig& target,
                                 luisa::compute::Function kernel,
                                 std::span<const LuisaParamSpec> expectedSpecs,
                                 LuisaCompiledArtifact& out,
                                 std::string& error) {
    EnsureDefaultLuisaLogLevel();
    if (!kernel) {
        error = "null compute kernel function";
        return false;
    }
    const auto option = DefaultShaderOption();
    LuisaCompiledArtifact artifact{};
    const auto block = kernel.block_size();
    artifact.BlockSize = {block.x, block.y, block.z};

    if (target.D3D12) {
        const auto dxTarget = BuildDxilTarget(target);
        const auto compiled = lc::dxil::compile_dxil(kernel, option, dxTarget);
        if (!compiled.succeeded()) {
            const auto diag = compiled.format_diagnostics();
            error = std::string{diag.data(), diag.size()};
            if (error.empty()) error = "upstream DXIL compute compilation failed";
            return false;
        }
        const auto args = kernel.arguments();
        std::vector<RootInfo> roots;
        roots.reserve(args.size());
        for (size_t i = 0; i < args.size(); ++i) {
            const auto usage = i < compiled.argument_usages.size() ? compiled.argument_usages[i].second
                                                                   : kernel.variable_usage(args[i].uid());
            roots.push_back(RootInfo{args[i].type(), usage, lc::spirv::kernel_argument_role::none});
        }
        artifact.PrimaryCode.assign(compiled.dxil_container.begin(), compiled.dxil_container.end());
        artifact.SecondaryCode.clear();
        artifact.ConstantUboData.clear();
        if (!BuildDxilArtifactLayout(target, LuisaArtifactKind::Compute, expectedSpecs, roots,
                                     compiled.properties, compiled.validation_count,
                                     compiled.use_buffer_bindless, compiled.use_tex2d_bindless,
                                     compiled.use_tex3d_bindless, artifact, error)) {
            return false;
        }
    } else {
        const auto spvTarget = BuildSpirvTarget(target);
        const auto compiled = lc::spirv::SpirvCodegenEntry::compile_spirv(
            kernel, option, spvTarget, false, false);
        if (compiled.spv_bin.empty()) {
            const auto block = kernel.block_size();
            error = "upstream SPIR-V compute compilation failed (block=" +
                    std::to_string(block.x) + "x" + std::to_string(block.y) + "x" + std::to_string(block.z) +
                    ", args=" + std::to_string(kernel.arguments().size()) +
                    ", properties=" + std::to_string(compiled.properties.size()) +
                    "; see Luisa logger for upstream diagnostics)";
            return false;
        }
        const auto args = kernel.arguments();
        std::vector<RootInfo> roots;
        roots.reserve(args.size());
        for (size_t i = 0; i < args.size(); ++i) {
            const auto usage = i < compiled.argument_usages.size() ? compiled.argument_usages[i].second
                                                                   : kernel.variable_usage(args[i].uid());
            const auto role = i < compiled.argument_roles.size() ? compiled.argument_roles[i]
                                                                 : lc::spirv::kernel_argument_role::none;
            roots.push_back(RootInfo{args[i].type(), usage, role});
        }
        artifact.PrimaryCode = WordsToBytes(compiled.spv_bin);
        artifact.SecondaryCode.clear();
        if (!BuildSpirvArtifactLayout(LuisaArtifactKind::Compute, expectedSpecs, roots, compiled, artifact, error)) {
            return false;
        }
    }
    out = std::move(artifact);
    return true;
}

}  // namespace luciora::compiler
