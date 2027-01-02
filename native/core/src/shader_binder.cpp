#include <luciora/core/shader_binder.h>
#include <luciora/core/raster_limits.h>

#include <radray/gpu/capabilities.h>
#include <radray/gpu_impl/backend/vulkan_impl.h>
#include <radray/gpu_impl/rhi_validation.h>
#include <radray/runtime/frame_slot.h>
#include <luisa/backends/common/storage_buffer_metadata.h>
#include <luisa/dsl/raster/raster_kernel.h>
#include <luisa/dsl/syntax.h>
#include <algorithm>
#include <array>
#include <memory_resource>
#include <numeric>

namespace luciora {
struct FullscreenVertex {
    unsigned Id;
    static auto luisa_compute_member_attributes() { return std::array{luisa::compute::Attribute{"vertex_id", ""}}; }
};
}  // namespace luciora
LUISA_STRUCT(luciora::FullscreenVertex, Id){};

namespace luciora {
namespace {
using shader_codegen::CompileRasterDxil, shader_codegen::CompileRasterSpirv, shader_codegen::kNoSlot;
using shader_codegen::RasterArgumentKind, shader_codegen::RasterRootArgument, shader_codegen::RasterStage;
using shader_codegen::RasterDxilBinary, shader_codegen::RasterShaderArtifact, shader_codegen::RasterSpirvBinary, shader_codegen::SpirvTarget;
namespace caps = gpu::capabilities;
using Kind = gpu::BindingKind;
using Property = lc::shader_abi::ShaderVariableType;
using Usage = luisa::compute::Usage;
using Stage = gpu::ShaderStage;
using PipelineStage = gpu::PipelineStage;
constexpr auto kGraphics = PipelineStage::VertexShader | PipelineStage::PixelShader;

gpu::BindingDescriptor Binding(uint32_t id, Kind kind, Stage stages, uint32_t reg, uint32_t space = 0, uint32_t count = 1) {
    return {
        .BindingId = id,
        .Kind = kind,
        .Count = count,
        .Stages = stages,
        .D3D12 = gpu::D3D12BindingDescriptor{gpu::GetBindingRegisterClass(kind), reg, space},
        .Vulkan = gpu::VulkanBindingDescriptor{space, reg},
    };
}

const gpu::vulkan::DeviceVulkan* VulkanDevice(gpu::Device& device) {
    return dynamic_cast<gpu::vulkan::DeviceVulkan*>(gpu::detail::UnwrapValidationObject(&device).Get());
}

SpirvTarget VulkanTarget(gpu::Device& device) {
    namespace target_feature = lc::spirv::target_feature;
    namespace raster_feature = lc::spirv::raster_feature;
    SpirvTarget target;
    auto& features = target.EnabledFeatures;
    if (device.GetCapability(caps::ShaderFloat16)) features |= target_feature::shader_float16;
    if (device.GetCapability(caps::ShaderInt16)) features |= target_feature::shader_int16;
    if (device.GetCapability(caps::ShaderInt8)) features |= target_feature::shader_int8;
    if (device.GetCapability(caps::ShaderInt64)) features |= target_feature::shader_int64;
    if (device.GetCapability(caps::StorageBuffer16BitAccess)) features |= target_feature::storage_buffer_16bit_access;
    if (device.GetCapability(caps::StorageBuffer8BitAccess)) features |= target_feature::storage_buffer_8bit_access;
    if (device.GetCapability(caps::ShaderBufferInt64Atomics)) features |= target_feature::shader_buffer_int64_atomics;
    if (device.GetCapability(caps::SamplerAnisotropy)) features |= target_feature::sampler_anisotropy;
    auto& raster = target.EnabledRasterFeatures;
    auto writes = device.GetCapability(caps::UavWriteStages);
    if (writes.HasFlag(Stage::Vertex)) raster |= raster_feature::kVertexPipelineStoresAndAtomics;
    if (writes.HasFlag(Stage::Pixel)) raster |= raster_feature::kFragmentStoresAndAtomics;
    if (device.GetCapability(caps::SampleRateShading)) raster |= raster_feature::kSampleRateShading;
    if (device.GetCapability(caps::ShaderDemoteToHelperInvocation)) raster |= raster_feature::kShaderDemoteToHelperInvocation;
    if (const auto* vk = VulkanDevice(device)) {
        const auto& core = vk->EnabledFeatures.Core;
        if (core.geometryShader) raster |= raster_feature::kGeometryShader;
        if (core.shaderStorageImageWriteWithoutFormat) features |= target_feature::storage_image_write_without_format;
        if (core.shaderSampledImageArrayDynamicIndexing) features |= target_feature::sampled_image_array_dynamic_indexing;
        if (core.shaderFloat64) features |= target_feature::shader_float64;
        // RadRay's generic subgroup queries describe compute. A shared target must cover both graphics stages.
        const auto& subgroup = vk->ExtProperties.Vulkan11;
        constexpr auto kStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
        if ((subgroup.subgroupSupportedStages & kStages) == kStages) {
            const auto ops = subgroup.subgroupSupportedOperations;
            if (ops & VK_SUBGROUP_FEATURE_BASIC_BIT) features |= target_feature::subgroup_basic;
            if (ops & VK_SUBGROUP_FEATURE_VOTE_BIT) features |= target_feature::subgroup_vote;
            if (ops & VK_SUBGROUP_FEATURE_ARITHMETIC_BIT) features |= target_feature::subgroup_arithmetic;
            if (ops & VK_SUBGROUP_FEATURE_BALLOT_BIT) features |= target_feature::subgroup_ballot;
            if (ops & VK_SUBGROUP_FEATURE_SHUFFLE_BIT) features |= target_feature::subgroup_shuffle;
        }
    }
    return target;
}

lc::dxil::DxilTarget DxilTarget(gpu::Device& device) {
    lc::dxil::DxilTarget target;
    auto model = std::min(device.GetCapability(caps::MaxShaderModel), 0x68u);
    target.max_shader_model = luisa::dxil::ShaderModel::cs(model >> 4, model & 15);
    target.min_shader_model = luisa::dxil::ShaderModel::cs(6, 0);
    target.enable_bindless = false;
    detail::ConfigureWaveOps(target, device.GetCapability(caps::SubgroupBasic), device.GetCapability(caps::MinWaveLaneCount), device.GetCapability(caps::MaxWaveLaneCount));
    target.enable_int64_atomics = model >= 0x66 && device.GetCapability(caps::ShaderBufferInt64Atomics);
    return target;
}

gpu::VertexFormat VertexFormat(luisa::compute::PixelFormat format) {
    using enum luisa::compute::PixelFormat;
    using V = gpu::VertexFormat;
    switch (format) {
        case RG8SInt: return V::SINT8X2;
        case RG8UInt: return V::UINT8X2;
        case RG8UNorm: return V::UNORM8X2;
        case RGBA8SInt: return V::SINT8X4;
        case RGBA8UInt: return V::UINT8X4;
        case RGBA8UNorm: return V::UNORM8X4;
        case RG16SInt: return V::SINT16X2;
        case RG16UInt: return V::UINT16X2;
        case RG16UNorm: return V::UNORM16X2;
        case RGBA16SInt: return V::SINT16X4;
        case RGBA16UInt: return V::UINT16X4;
        case RGBA16UNorm: return V::UNORM16X4;
        case R32SInt: return V::SINT32;
        case R32UInt: return V::UINT32;
        case RG32SInt: return V::SINT32X2;
        case RG32UInt: return V::UINT32X2;
        case RGBA32SInt: return V::SINT32X4;
        case RGBA32UInt: return V::UINT32X4;
        case RG16F: return V::FLOAT16X2;
        case RGBA16F: return V::FLOAT16X4;
        case R32F: return V::FLOAT32;
        case RG32F: return V::FLOAT32X2;
        case RGBA32F: return V::FLOAT32X4;
        default: return V::UNKNOWN;
    }
}

bool Writable(const RasterRootArgument& arg) { return arg.Access == Usage::WRITE || arg.Access == Usage::READ_WRITE; }

lc::raster::ColorClass NumericClass(gpu::TextureFormat format) {
    using Color = lc::raster::ColorClass;
    return gpu::IsUintFormat(format) ? Color::uint : gpu::IsSintFormat(format) ? Color::sint
                                                                               : Color::floating;
}

uint32_t ViewStride(const RasterRootArgument& arg) {
    // Byte buffers and one-byte elements use raw views through SM 6.8.
    return arg.ElementStride > 1 ? arg.ElementStride : 0;
}

bool UploadConstants(gpu::Buffer& buffer, std::span<const std::byte> data) {
    auto dst = buffer.GetMappedData();
    if (!dst) return false;
    std::memcpy(dst.Get(), data.data(), data.size());
    return buffer.FlushMappedRange({0, data.size()});
}
}  // namespace

std::unique_ptr<ShaderAbiBinder> ShaderAbiBinder::Create(radray::DeviceContext& context, bool validation) {
    auto result = std::unique_ptr<ShaderAbiBinder>(new ShaderAbiBinder(context));
    auto& device = context.GetDevice();
    const bool vk = device.GetBackend() == gpu::GpuBackend::Vulkan;
    if (vk)
        result->_spirv = VulkanTarget(device);
    else
        result->_dxil = DxilTarget(device);
    // D3D12's debug layer reports a cold PipelineLibrary lookup as warning 971.
    if (vk || !validation) result->_cache = context.GetPipelineCache().Get();
    result->_storageAlignment = std::max<uint64_t>(4, device.GetCapability(caps::StorageBufferOffsetAlignment));
    result->_maxStorageRange = device.GetCapability(caps::MaxStorageBufferRange);
    const auto heap = Binding(0, Kind::Sampler, Stage::Graphics, 0, 1, 16);
    result->_samplerLayout = device.CreateBindingGroupLayout({{&heap, 1}}).Release();
    if (!result->_samplerLayout) return nullptr;
    result->_samplers = device.CreateShaderParameterSet({result->_samplerLayout.get()}).Release();
    if (!result->_samplers) return nullptr;
    using enum gpu::AddressMode;
    constexpr std::array kModes{ClampToEdge, Repeat, Mirror, ClampToBorder};
    const auto aniso = device.GetCapability(caps::SamplerAnisotropy) ? static_cast<uint32_t>(std::min(16.f, device.GetCapability(caps::MaxSamplerAnisotropy))) : 1u;
    for (uint32_t index = 0; index < 16; ++index) {
        // The configured-sampler ABI is address-major on both backends.
        const auto address = kModes[index / 4];
        const auto filter = index % 4;
        const auto linear = gpu::FilterMode::Linear, nearest = gpu::FilterMode::Nearest;
        auto sampler = device.GetOrCreateSampler({
            .AddressS = address,
            .AddressT = address,
            .AddressR = address,
            .MinFilter = filter ? linear : nearest,
            .MagFilter = filter ? linear : nearest,
            .MipmapFilter = filter >= 2 ? linear : nearest,
            .LodMax = vk ? 1000.f : 16.f,
            .AnisotropyClamp = filter == 3 ? aniso : 1u,
            .BorderColor = gpu::SamplerBorderColor::FloatTransparentBlack,
        });
        if (!sampler || !result->_samplers->Set(0, index, sampler.Get())) return nullptr;
    }
    if (!result->_samplers->FlushWrites()) return nullptr;
    return result;
}

std::unique_ptr<RasterProgram> ShaderAbiBinder::CompileFullscreen(std::string& diagnostic) {
    using luisa::compute::Float4, luisa::compute::make_float4, luisa::compute::RasterKernel, luisa::compute::RasterStageKernel, luisa::compute::select, luisa::compute::Var;
    const float flip = ndcYFlip(_context.GetDevice().GetBackend());
    RasterStageKernel vs = [flip](Var<FullscreenVertex> v) noexcept {
        return make_float4(select(-1.f, 3.f, v.Id == 1u), select(-1.f, 3.f, v.Id == 2u) * flip, 0.f, 1.f);
    };
    RasterStageKernel ps = [](Float4) noexcept { return make_float4(0.f, 0.f, 0.f, 1.f); };
    RasterKernel<decltype(vs), decltype(ps)> kernel{vs, ps};
    const std::array colors{gpu::ColorTargetState::Default(gpu::TextureFormat::RGBA8_UNORM)};
    return Compile({}, kernel.vert(), kernel.pixel(), {colors}, diagnostic);
}

std::unique_ptr<RasterProgram> ShaderAbiBinder::Compile(const luisa::compute::MeshFormat& mesh, luisa::compute::Function vertex,
                                                        luisa::compute::Function pixel, const RasterState& state, std::string& diagnostic,
                                                        const luisa::compute::ShaderOption& options) {
    auto& device = _context.GetDevice();
    const bool vk = device.GetBackend() == gpu::GpuBackend::Vulkan;
    auto result = vk ? CompileRasterSpirv(mesh, vertex, pixel, options, _spirv) : CompileRasterDxil(mesh, vertex, pixel, options, _dxil);
    diagnostic = result.FormatDiagnostics().c_str();
    if (!result.Artifact) return nullptr;
    auto fail = [&](const char* message) -> std::unique_ptr<RasterProgram> {
        diagnostic = message;
        return nullptr;
    };
    auto program = std::unique_ptr<RasterProgram>(new RasterProgram(*this, std::move(*result.Artifact)));
    const auto& artifact = program->Artifact();
    const auto& io = artifact.Interface;
    if (!artifact.Captures.empty()) return fail("Use explicit root parameters instead of implicit LC device captures.");
    if (!artifact.Printers.empty()) return fail("Raster shader printing is unsupported.");
    if (artifact.UsesBindlessBuffers || artifact.UsesBindlessTextures2D || artifact.UsesBindlessTextures3D) return fail("Bindless heaps are unsupported.");
    for (const auto& arg : artifact.Arguments) {
        if (arg.Kind == RasterArgumentKind::BindlessArray) return fail("Bindless arrays are unsupported.");
        if (arg.Kind == RasterArgumentKind::Accel) return fail("Acceleration structures are unsupported.");
        if (arg.Kind == RasterArgumentKind::IndirectDispatchBuffer) return fail("Indirect dispatch buffers are unsupported.");
        if (arg.IsResource() && arg.BindingCount != 1) return fail("Use separate non-overlapping sampled and writable texture views.");
    }
    if (io.color_count != state.Colors.size() || io.color_count > device.GetCapability(caps::MaxColorAttachments)) return fail("Color attachment count mismatch.");
    if (!state.DepthStencil && (!io.color_count || io.depth != lc::raster::Depth::none)) return fail("Missing depth attachment.");
    for (size_t i = 0; i < state.Colors.size(); ++i) {
        auto format = state.Colors[i].Format;
        auto numeric = NumericClass(format);
        if (format == gpu::TextureFormat::UNKNOWN || gpu::IsDepthStencilFormat(format) || numeric != io.colors[i] ||
            (numeric != lc::raster::ColorClass::floating && state.Colors[i].Blend)) return fail("Incompatible color target format or blend.");
    }
    if (io.mesh.deferred() && io.mesh.attribute_count) return fail("A physical mesh layout is required for vertex attributes.");
    std::vector<gpu::VertexBufferLayout> streams;
    std::vector<gpu::VertexAttribute> attributes;
    if (!io.mesh.deferred()) {
        for (uint32_t i = 0; i < io.mesh.stream_count; ++i) streams.push_back({i, io.mesh.strides[i], gpu::VertexStepMode::Vertex});
        for (auto a : io.mesh.inputs()) {
            const auto semantic = static_cast<uint32_t>(a.semantic);
            const auto format = VertexFormat(a.format());
            if (format == gpu::VertexFormat::UNKNOWN) return fail("Unsupported vertex format.");
            attributes.push_back({a.stream, a.offset, "ATTR", semantic, format, semantic});
        }
    }
    if (const auto* spv = luisa::get_if<RasterSpirvBinary>(&artifact.Binary)) {
        const auto* native = VulkanDevice(device);
        if (!native) return fail("Cannot query Vulkan raster limits.");
        if (const auto* error = detail::VulkanRasterLimitError(native->Properties.limits, io)) return fail(error);
        if (spv->VertexPushConstantSize != sizeof(DrawConstants) || spv->FragmentPushConstantSize != sizeof(DrawConstants) ||
            (spv->RequiredFeatures & ~_spirv.EnabledFeatures) || (spv->RequiredFeatures2 & ~_spirv.EnabledFeatures2) ||
            (spv->RequiredRasterFeatures & ~_spirv.EnabledRasterFeatures)) return fail("Unsupported SPIR-V draw ABI or features.");
        for (auto role : spv->ArgumentRoles) {
            if (role & ~lc::spirv::kernel_argument_role::texture_base_only) return fail("Unsupported SPIR-V resource role.");
        }
        if (!spv->ConstantUboData.empty()) {
            const auto& data = spv->ConstantUboData;
            if (data.size() > device.GetCapability(caps::MaxUniformBufferRange)) return fail("Constant UBO exceeds device limit.");
            program->_constants = device.CreateBuffer({.Size = data.size(), .Memory = gpu::MemoryType::HostUpload, .Usage = gpu::BufferUse::MapWrite | gpu::BufferUse::CBuffer}).Release();
            if (!program->_constants || !UploadConstants(*program->_constants, {data.data(), data.size()})) return fail("Constant UBO upload failed.");
        }
    } else {
        const auto& dx = luisa::get<RasterDxilBinary>(artifact.Binary);
        using Feature = lc::dxil::DxilTargetFeatureMask;
        if (dx.UsesBarycentrics || lc::dxil::has_feature(dx.RequiredFeatures, Feature::Float64) ||
            (lc::dxil::has_feature(dx.RequiredFeatures, Feature::Native16Bit) && !device.GetCapability(caps::ShaderFloat16))) return fail("Unsupported DXIL raster features.");
    }
    std::vector<gpu::BindingDescriptor> bindings;
    auto add = [&](uint32_t index, Kind kind, Stage stages) {
        auto p = artifact.Bindings[index];
        bindings.push_back(Binding(index, kind, stages, p.register_index, p.space_index));
    };
    if (artifact.Global.TotalBytes) add(artifact.Global.BindingIndex, Kind::RawBuffer, Stage::Graphics);
    if (program->_constants) add(artifact.ConstantUboBinding, Kind::CBuffer, Stage::Graphics);
    for (const auto& arg : artifact.Arguments) {
        if (!arg.IsResource()) continue;
        auto stage = arg.Stage == RasterStage::Vertex ? Stage::Vertex : Stage::Pixel;
        if (Writable(arg) && !device.GetCapability(caps::UavWriteStages).HasFlag(stage)) return fail("Shader stage cannot write UAVs.");
        Kind kind;
        switch (artifact.Bindings[arg.FirstBinding].type) {
            case Property::StructuredBuffer: kind = ViewStride(arg) ? Kind::StructuredBuffer : Kind::RawBuffer; break;
            case Property::RWStructuredBuffer: kind = ViewStride(arg) ? Kind::RWStructuredBuffer : Kind::RWRawBuffer; break;
            case Property::SRVTextureHeap: kind = Kind::Texture; break;
            case Property::UAVTextureHeap: kind = Kind::RWTexture; break;
            default: return fail("Unexpected raster resource property.");
        }
        add(arg.FirstBinding, kind, stage);
    }
    std::vector<gpu::PipelineLayoutGroupDescriptor> groups;
    if (!bindings.empty()) {
        program->_resources = device.CreateBindingGroupLayout({bindings}).Release();
        if (!program->_resources) return fail("Resource group creation failed.");
        groups.push_back({0, program->_resources.get()});
    }
    groups.push_back({1, _samplerLayout.get()});
    const gpu::PushConstantDescriptor push{
        .PushId = 0,
        .Size = sizeof(DrawConstants),
        .Stages = Stage::Graphics,
        .D3D12 = gpu::PushConstantDescriptor::D3D12Location{0, 0},
        .Vulkan = gpu::PushConstantDescriptor::VulkanLocation{0},
    };
    program->_layout = device.CreatePipelineLayout({groups, {&push, 1}}).Release();
    if (!program->_layout) return fail("Pipeline layout creation failed.");
    auto shader = [&](auto bytes, Stage stage) {
        return device.CreateShader({{bytes.data(), bytes.size()}, vk ? gpu::ShaderBlobCategory::SPIRV : gpu::ShaderBlobCategory::DXIL, stage}).Release();
    };
    program->_vertex = shader(artifact.VertexBytecode(), Stage::Vertex);
    program->_pixel = shader(artifact.FragmentBytecode(), Stage::Pixel);
    if (!program->_vertex || !program->_pixel) return fail("Shader creation failed.");
    const gpu::GraphicsPipelineStateDescriptor pipeline{
        .PipelineLayout = program->_layout.get(),
        .VS = gpu::ShaderEntry{program->_vertex.get(), RasterShaderArtifact::kEntryPoint},
        .PS = gpu::ShaderEntry{program->_pixel.get(), RasterShaderArtifact::kEntryPoint},
        .VertexInput = {streams, attributes},
        .Primitive = state.Primitive,
        .DepthStencil = state.DepthStencil,
        .MultiSample = state.MultiSample,
        .ColorTargets = state.Colors,
        .Cache = _cache,
    };
    program->_pipeline = device.CreateGraphicsPipelineState(pipeline).Release();
    if (!program->_pipeline) return fail("Graphics PSO creation failed.");
    return program;
}

GlobalArgPacker::GlobalArgPacker(const RasterProgram& program)
    : _program(program), _roots(program.Artifact().Arguments.size()), _bytes(program.Artifact().Global.TotalBytes, std::byte{}) {}

bool GlobalArgPacker::SetBuffer(uint32_t index, radray::RDGBufferHandle buffer, gpu::BufferRange range) {
    if (_state != State::Packing || !buffer.IsValid() || index >= _roots.size() || _program.Artifact().Arguments[index].Kind != RasterArgumentKind::Buffer) return false;
    _roots[index] = {.Assigned = true, .Buffer = buffer, .Range = range};
    return true;
}

bool GlobalArgPacker::SetTexture(uint32_t index, radray::RDGTextureHandle texture, uint32_t baseMip) {
    if (_state != State::Packing || !texture.IsValid() || index >= _roots.size() || _program.Artifact().Arguments[index].Kind != RasterArgumentKind::Texture) return false;
    _roots[index] = {.Assigned = true, .Texture = texture, .Mips = {.ArrayLayerCount = 1, .BaseMipLevel = baseMip}};
    return true;
}

bool GlobalArgPacker::Upload(radray::RDGBuilder& graph) {
    if (_state != State::Packing) return false;
    const auto& artifact = _program.Artifact();
    const auto& layout = artifact.Global;
    const auto* spv = luisa::get_if<RasterSpirvBinary>(&artifact.Binary);
    for (size_t i = 0; i < _roots.size(); ++i) {
        const auto& arg = artifact.Arguments[i];
        auto& root = _roots[i];
        if (!root.Assigned) return false;
        if (!arg.IsResource()) continue;
        lc::StorageBufferMetadata metadata{};
        uint32_t word{};
        if (arg.Kind == RasterArgumentKind::Buffer) {
            const auto desc = graph.GetBufferDescriptor(root.Buffer);
            if (!desc || root.Range.Offset >= desc->Size || !desc->Usage.HasFlag(Writable(arg) ? gpu::BufferUse::UnorderedAccess : gpu::BufferUse::Resource)) return false;
            const auto available = desc->Size - root.Range.Offset;
            const auto size = root.Range.Size == gpu::BufferRange::All() ? available : root.Range.Size;
            const auto stride = std::max(1u, arg.ElementStride);
            if (!size || size > available || size % stride || root.Range.Offset % stride || size / stride > UINT32_MAX) return false;
            word = static_cast<uint32_t>(size / stride);
            metadata.logical_size_bytes = size;
            // RDG aligns the page slice. Preserve whole elements when rounding a Vulkan subview down.
            if (spv) metadata.descriptor_bias_bytes = root.Range.Offset % std::lcm(_program._owner._storageAlignment, stride);
            root.DescriptorRange = {root.Range.Offset - metadata.descriptor_bias_bytes, size + metadata.descriptor_bias_bytes};
            const auto limit = _program._owner._maxStorageRange;
            if (limit && root.DescriptorRange.Size > limit) return false;
            if (!ViewStride(arg) && (root.DescriptorRange.Size % 4 || root.DescriptorRange.Offset % 4)) return false;
        } else {
            const auto desc = graph.GetTextureDescriptor(root.Texture);
            word = root.Mips.BaseMipLevel;
            const auto dim = arg.TextureDimension == 2 ? gpu::TextureDimension::Dim2D : gpu::TextureDimension::Dim3D;
            if (!desc || desc->Dim != dim || desc->Format == gpu::TextureFormat::UNKNOWN || gpu::IsDepthStencilFormat(desc->Format) ||
                NumericClass(desc->Format) != arg.TextureClass || word >= desc->MipLevels || desc->SampleCount != 1 ||
                !desc->Usage.HasFlag(Writable(arg) ? gpu::TextureUse::UnorderedAccess : gpu::TextureUse::Resource)) return false;
            metadata.descriptor_bias_bytes = word;
            const bool baseOnly = Writable(arg) || (spv && (spv->ArgumentRoles[i] & lc::spirv::kernel_argument_role::texture_base_only));
            root.Mips.MipLevelCount = baseOnly ? 1 : desc->MipLevels - word;
        }
        if (arg.MetadataIndex == kNoSlot) continue;
        auto* dst = _bytes.data() + layout.TrailerOffset + arg.MetadataIndex * layout.TrailerStride;
        if (spv)
            std::memcpy(dst, &metadata, sizeof(metadata));
        else
            std::memcpy(dst, &word, sizeof(word));
    }
    // Graph registration can consume _bytes. No failure past this point may reopen the packer.
    _state = State::Failed;
    if (_program._constants) {
        _constants = graph.ImportBuffer(_program._constants.get(), gpu::BufferSyncState::CBuffer(kGraphics));
        if (!_constants.IsValid()) return false;
    }
    if (!_bytes.empty()) {
        _global = graph.CreateDynamicBuffer({.MaxSize = layout.TotalBytes, .Usage = gpu::BufferUse::Resource, .Alignment = 32},
                                            radray::RDGUploadSource::OwnedBytes(std::move(_bytes)));
        if (!_global.IsValid()) return false;
    }
    _state = State::Uploaded;
    return true;
}

void GlobalArgPacker::DeclareResources(radray::RDGRasterPassBuilder& pass) const {
    if (_state != State::Uploaded) return;
    if (_global.IsValid()) pass.ReadBuffer(_global, gpu::BufferSyncState::ShaderRead(kGraphics));
    if (_constants.IsValid()) pass.ReadBuffer(_constants, gpu::BufferSyncState::CBuffer(kGraphics));
    for (size_t i = 0; i < _roots.size(); ++i) {
        const auto& arg = _program.Artifact().Arguments[i];
        const auto& root = _roots[i];
        auto stage = arg.Stage == RasterStage::Vertex ? PipelineStage::VertexShader : PipelineStage::PixelShader;
        if (root.Buffer.IsValid()) {
            if (arg.Access == Usage::READ_WRITE)
                pass.ReadWriteBuffer(root.Buffer, gpu::BufferSyncState::StorageReadWrite(stage));
            else if (Writable(arg))
                pass.WriteBuffer(root.Buffer, gpu::BufferSyncState::StorageWrite(stage));
            else
                pass.ReadBuffer(root.Buffer, gpu::BufferSyncState::ShaderRead(stage));
        } else if (root.Texture.IsValid()) {
            if (Writable(arg))
                pass.WriteTexture(root.Texture, root.Mips, gpu::TextureSyncState::StorageWrite(stage));
            else
                pass.ReadTexture(root.Texture, root.Mips, gpu::TextureSyncState::ShaderRead(stage));
        }
    }
}

bool GlobalArgPacker::Prepare(radray::RDGPrepareContext& context) {
    if (_state != State::Uploaded || &context.GetSlot().GetDevice() != &_program._owner._context.GetDevice()) return false;
    if (!_program._resources) return true;
    const auto& artifact = _program.Artifact();
    std::pmr::vector<radray::TransientParameterBinding> bindings{&context.GetSlot().GetScratchMemoryResource()};
    bindings.reserve(artifact.Bindings.size());
    auto buffer = [&](uint32_t id, radray::RDGBufferHandle handle, gpu::BufferRange range, uint32_t stride) {
        const auto slice = context.ResolveBuffer(handle);
        if (!slice.Buffer || range.Offset > slice.Size || range.Size > slice.Size - range.Offset) return false;
        range.Offset += slice.Offset;
        const auto alignment = stride ? stride : 4u;
        if (range.Offset % alignment || range.Size % alignment) return false;
        bindings.push_back({id, 0, gpu::ShaderBufferBinding{slice.Buffer.Get(), range, stride}});
        return true;
    };
    if (_global.IsValid() && !buffer(artifact.Global.BindingIndex, _global, {0, artifact.Global.TotalBytes}, 0)) return false;
    if (_constants.IsValid() && !buffer(artifact.ConstantUboBinding, _constants, {0, _program._constants->GetDesc().Size}, 0)) return false;
    for (size_t i = 0; i < _roots.size(); ++i) {
        const auto& arg = artifact.Arguments[i];
        const auto& root = _roots[i];
        if (root.Buffer.IsValid()) {
            if (!buffer(arg.FirstBinding, root.Buffer, root.DescriptorRange, ViewStride(arg))) return false;
        } else if (root.Texture.IsValid()) {
            const auto usage = Writable(arg) ? gpu::TextureViewUsage::UnorderedAccess : gpu::TextureViewUsage::Resource;
            auto view = context.ResolveView(root.Texture, {.Range = root.Mips, .Usage = usage});
            if (!view) return false;
            bindings.push_back({arg.FirstBinding, 0, view.Get()});
        }
    }
    _set = context.GetSlot().AcquireParameterSet(_program._resources, bindings).Get();
    return _set != nullptr;
}

bool GlobalArgPacker::Bind(gpu::GraphicsCommandEncoder& encoder, DrawConstants draw, std::span<const gpu::VertexBufferBinding> vertices) const {
    if (_state != State::Uploaded || (_program._resources && !_set)) return false;
    const auto& mesh = _program.Artifact().Interface.mesh;
    if (vertices.size() != (mesh.deferred() ? 0u : mesh.stream_count)) return false;
    encoder.BindGraphicsPipelineState(_program._pipeline.get());
    if (!vertices.empty()) encoder.BindVertexBuffers(vertices);
    if (_set) encoder.BindShaderParameterSet(0, _set);
    encoder.BindShaderParameterSet(1, _program._owner._samplers.get());
    return encoder.SetPushConstants(0, 0, std::as_bytes(std::span{&draw, 1}));
}

bool GlobalArgPacker::Draw(gpu::GraphicsCommandEncoder& encoder, gpu::DrawIndirectArguments args, uint32_t objectId, std::span<const gpu::VertexBufferBinding> vertices) const {
    if (!Bind(encoder, {objectId, args.FirstInstance, args.FirstVertex}, vertices)) return false;
    encoder.Draw(args.VertexCount, args.InstanceCount, args.FirstVertex, args.FirstInstance);
    return true;
}

bool GlobalArgPacker::DrawIndexed(gpu::GraphicsCommandEncoder& encoder, gpu::DrawIndexedIndirectArguments args, gpu::IndexBufferView indices,
                                  uint32_t objectId, std::span<const gpu::VertexBufferBinding> vertices) const {
    // DXIL adds the signed vertex offset modulo 2^32. FirstIndex only selects the index-buffer subrange.
    if (!Bind(encoder, {objectId, args.FirstInstance, static_cast<uint32_t>(args.VertexOffset)}, vertices)) return false;
    encoder.BindIndexBuffer(indices);
    encoder.DrawIndexed(args.IndexCount, args.InstanceCount, args.FirstIndex, args.VertexOffset, args.FirstInstance);
    return true;
}
}  // namespace luciora
