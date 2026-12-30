#include "program/luisa_program.h"

#include "core/visible_scene.h"
#include "program/rhi_pipeline_library.h"
#include "shader/builtin_output_shaders.h"
#include "shader/builtin_terrain_shaders.h"

#include <radray/gpu/capabilities.h>
#include <radray/logger.h>
#include <radray/runtime/frame_slot.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <numeric>
#include <string>

namespace luciora {
namespace {

constexpr std::array<uint32_t, 5> kAnisoTiers{1u, 2u, 4u, 8u, 16u};

compiler::LuisaTargetConfig BuildTargetConfig(radray::gpu::Device& device, const DeviceCaps& caps) noexcept {
    const uint32_t minWaveLanes = device.GetCapability(radray::gpu::capabilities::MinWaveLaneCount);
    const uint32_t maxWaveLanes = device.GetCapability(radray::gpu::capabilities::MaxWaveLaneCount);
    const bool subgroupBasic = device.GetCapability(radray::gpu::capabilities::SubgroupBasic);
    const bool subgroupVote = device.GetCapability(radray::gpu::capabilities::SubgroupVote);
    const bool subgroupArithmetic = device.GetCapability(radray::gpu::capabilities::SubgroupArithmetic);
    const bool subgroupBallot = device.GetCapability(radray::gpu::capabilities::SubgroupBallot);
    const bool subgroupShuffle = device.GetCapability(radray::gpu::capabilities::SubgroupShuffle);
    const auto uavWriteStages = device.GetCapability(radray::gpu::capabilities::UavWriteStages);
    compiler::LuisaTargetConfig cfg{};
    cfg.D3D12 = device.GetBackend() == radray::gpu::GpuBackend::D3D12;
    cfg.MaxShaderModel = device.GetCapability(radray::gpu::capabilities::MaxShaderModel);
    cfg.MinWaveLanes = minWaveLanes ? minWaveLanes : 32u;
    cfg.MaxWaveLanes = maxWaveLanes ? maxWaveLanes : 32u;
    cfg.SamplerAnisotropy = caps.SamplerAnisotropy;
    cfg.ShaderDemoteToHelperInvocation = device.GetCapability(radray::gpu::capabilities::ShaderDemoteToHelperInvocation);
    cfg.ShaderFloat16 = device.GetCapability(radray::gpu::capabilities::ShaderFloat16);
    cfg.ShaderInt16 = device.GetCapability(radray::gpu::capabilities::ShaderInt16);
    cfg.ShaderInt8 = device.GetCapability(radray::gpu::capabilities::ShaderInt8);
    cfg.ShaderInt64 = device.GetCapability(radray::gpu::capabilities::ShaderInt64);
    cfg.StorageBuffer16BitAccess = device.GetCapability(radray::gpu::capabilities::StorageBuffer16BitAccess);
    cfg.StorageBuffer8BitAccess = device.GetCapability(radray::gpu::capabilities::StorageBuffer8BitAccess);
    cfg.ShaderBufferInt64Atomics = device.GetCapability(radray::gpu::capabilities::ShaderBufferInt64Atomics);
    cfg.ShaderSharedInt64Atomics = device.GetCapability(radray::gpu::capabilities::ShaderSharedInt64Atomics);
    cfg.SubgroupBasic = subgroupBasic;
    cfg.SubgroupVote = subgroupVote;
    cfg.SubgroupArithmetic = subgroupArithmetic;
    cfg.SubgroupBallot = subgroupBallot;
    cfg.SubgroupShuffle = subgroupShuffle;
    cfg.DescriptorIndexing = caps.DescriptorIndexing;
    cfg.WaveOps = subgroupBasic || subgroupVote || subgroupArithmetic || subgroupBallot || subgroupShuffle;
    cfg.VertexStoresAndAtomics = bool(uavWriteStages & radray::gpu::ShaderStage::Vertex);
    cfg.FragmentStoresAndAtomics = bool(uavWriteStages & radray::gpu::ShaderStage::Pixel);
    cfg.StorageImageWriteWithoutFormat = true;
    return cfg;
}

std::pair<radray::gpu::BindingKind, radray::gpu::BindingRegisterClass> MapBindingRole(
    compiler::LuisaBindingRole role) noexcept {
    using radray::gpu::BindingKind;
    using radray::gpu::BindingRegisterClass;
    switch (role) {
        case compiler::LuisaBindingRole::ConstantBuffer: return {BindingKind::CBuffer, BindingRegisterClass::CBV};
        case compiler::LuisaBindingRole::RawBuffer: return {BindingKind::RawBuffer, BindingRegisterClass::SRV};
        case compiler::LuisaBindingRole::StructuredBuffer: return {BindingKind::StructuredBuffer, BindingRegisterClass::SRV};
        case compiler::LuisaBindingRole::RWRawBuffer: return {BindingKind::RWRawBuffer, BindingRegisterClass::UAV};
        case compiler::LuisaBindingRole::RWStructuredBuffer: return {BindingKind::RWStructuredBuffer, BindingRegisterClass::UAV};
        case compiler::LuisaBindingRole::Texture2D:
        case compiler::LuisaBindingRole::Texture3D:
            return {BindingKind::Texture, BindingRegisterClass::SRV};
        case compiler::LuisaBindingRole::RWTexture2D:
        case compiler::LuisaBindingRole::RWTexture3D:
            return {BindingKind::RWTexture, BindingRegisterClass::UAV};
    }
    return {BindingKind::RawBuffer, BindingRegisterClass::SRV};
}

uint64_t AlignUp(uint64_t value, uint64_t alignment) noexcept {
    if (alignment <= 1u) return value;
    const uint64_t rem = value % alignment;
    return rem == 0u ? value : value + (alignment - rem);
}

radray::gpu::SamplerDescriptor DecodeLuisaSampler(uint32_t slot, uint32_t anisotropyTier, bool supportsAniso) noexcept {
    using radray::gpu::AddressMode;
    using radray::gpu::FilterMode;
    using radray::gpu::SamplerBorderColor;
    const auto decoded = compiler::DecodeLuisaSamplerHeapSlot(slot);

    AddressMode address = AddressMode::ClampToEdge;
    switch (decoded.Address) {
        case compiler::LuisaSamplerAddress::Edge: address = AddressMode::ClampToEdge; break;
        case compiler::LuisaSamplerAddress::Repeat: address = AddressMode::Repeat; break;
        case compiler::LuisaSamplerAddress::Mirror: address = AddressMode::Mirror; break;
        case compiler::LuisaSamplerAddress::Zero: address = AddressMode::ClampToBorder; break;
    }

    radray::gpu::SamplerDescriptor desc{};
    desc.AddressS = address;
    desc.AddressT = address;
    desc.AddressR = address;
    desc.BorderColor = SamplerBorderColor::FloatTransparentBlack;
    desc.LodMin = 0.0f;
    desc.LodMax = 1000.0f;
    desc.AnisotropyClamp = 1u;

    switch (decoded.Filter) {
        case compiler::LuisaSamplerFilter::Point:
            desc.MinFilter = FilterMode::Nearest;
            desc.MagFilter = FilterMode::Nearest;
            desc.MipmapFilter = FilterMode::Nearest;
            break;
        case compiler::LuisaSamplerFilter::LinearPoint:
            desc.MinFilter = FilterMode::Linear;
            desc.MagFilter = FilterMode::Linear;
            desc.MipmapFilter = FilterMode::Nearest;
            break;
        case compiler::LuisaSamplerFilter::LinearLinear:
            desc.MinFilter = FilterMode::Linear;
            desc.MagFilter = FilterMode::Linear;
            desc.MipmapFilter = FilterMode::Linear;
            break;
        case compiler::LuisaSamplerFilter::Anisotropic:
            desc.MinFilter = FilterMode::Linear;
            desc.MagFilter = FilterMode::Linear;
            desc.MipmapFilter = FilterMode::Linear;
            desc.AnisotropyClamp = supportsAniso ? std::max(1u, anisotropyTier) : 1u;
            break;
    }
    return desc;
}

size_t SelectAnisotropyTier(uint32_t requested, float maxAnisotropy, bool supportsAniso) noexcept {
    if (!supportsAniso || maxAnisotropy < 2.0f || requested <= 1u) return 0u;
    const uint32_t clamped = std::min<uint32_t>(requested, static_cast<uint32_t>(maxAnisotropy));
    for (size_t i = 0; i < kAnisoTiers.size(); ++i) {
        if (clamped <= kAnisoTiers[i]) return i;
    }
    return kAnisoTiers.size() - 1u;
}

uint8_t MapColorNumericClass(radray::gpu::TextureFormat format) noexcept {
    using F = radray::gpu::TextureFormat;
    switch (format) {
        case F::R8_SINT:
        case F::R16_SINT:
        case F::RG8_SINT:
        case F::R32_SINT:
        case F::RG16_SINT:
        case F::RGBA8_SINT:
        case F::RG32_SINT:
        case F::RGBA16_SINT:
        case F::RGBA32_SINT:
            return 1u;
        case F::R8_UINT:
        case F::R16_UINT:
        case F::RG8_UINT:
        case F::R32_UINT:
        case F::RG16_UINT:
        case F::RGBA8_UINT:
        case F::RGB10A2_UINT:
        case F::RG32_UINT:
        case F::RGBA16_UINT:
        case F::RGBA32_UINT:
            return 2u;
        case F::R8_SNORM:
        case F::R8_UNORM:
        case F::R16_SNORM:
        case F::R16_UNORM:
        case F::R16_FLOAT:
        case F::RG8_SNORM:
        case F::RG8_UNORM:
        case F::R32_FLOAT:
        case F::RG16_SNORM:
        case F::RG16_UNORM:
        case F::RG16_FLOAT:
        case F::RGBA8_SNORM:
        case F::RGBA8_UNORM:
        case F::RGBA8_UNORM_SRGB:
        case F::BGRA8_UNORM:
        case F::BGRA8_UNORM_SRGB:
        case F::RGB10A2_UNORM:
        case F::RG11B10_FLOAT:
        case F::RG32_FLOAT:
        case F::RGBA16_SNORM:
        case F::RGBA16_UNORM:
        case F::RGBA16_FLOAT:
        case F::RGBA32_FLOAT:
            return 0u;
        default:
            return 255u;
    }
}

compiler::LuisaVertexInputAttr MapVertexInputAttr(const radray::gpu::VertexAttribute& attr) noexcept {
    using F = radray::gpu::VertexFormat;
    using K = compiler::LuisaChannelKind;
    switch (attr.Format) {
        case F::UINT8X2: return {attr.Location, K::Uint, 2u};
        case F::UINT8X4: return {attr.Location, K::Uint, 4u};
        case F::SINT8X2: return {attr.Location, K::Int, 2u};
        case F::SINT8X4: return {attr.Location, K::Int, 4u};
        case F::UNORM8X2: return {attr.Location, K::Float, 2u};
        case F::UNORM8X4: return {attr.Location, K::Float, 4u};
        case F::SNORM8X2: return {attr.Location, K::Float, 2u};
        case F::SNORM8X4: return {attr.Location, K::Float, 4u};
        case F::UINT16X2: return {attr.Location, K::Uint, 2u};
        case F::UINT16X4: return {attr.Location, K::Uint, 4u};
        case F::SINT16X2: return {attr.Location, K::Int, 2u};
        case F::SINT16X4: return {attr.Location, K::Int, 4u};
        case F::UNORM16X2: return {attr.Location, K::Float, 2u};
        case F::UNORM16X4: return {attr.Location, K::Float, 4u};
        case F::SNORM16X2: return {attr.Location, K::Float, 2u};
        case F::SNORM16X4: return {attr.Location, K::Float, 4u};
        case F::FLOAT16X2: return {attr.Location, K::Float, 2u};
        case F::FLOAT16X4: return {attr.Location, K::Float, 4u};
        case F::UINT32: return {attr.Location, K::Uint, 1u};
        case F::UINT32X2: return {attr.Location, K::Uint, 2u};
        case F::UINT32X3: return {attr.Location, K::Uint, 3u};
        case F::UINT32X4: return {attr.Location, K::Uint, 4u};
        case F::SINT32: return {attr.Location, K::Int, 1u};
        case F::SINT32X2: return {attr.Location, K::Int, 2u};
        case F::SINT32X3: return {attr.Location, K::Int, 3u};
        case F::SINT32X4: return {attr.Location, K::Int, 4u};
        case F::FLOAT32: return {attr.Location, K::Float, 1u};
        case F::FLOAT32X2: return {attr.Location, K::Float, 2u};
        case F::FLOAT32X3: return {attr.Location, K::Float, 3u};
        case F::FLOAT32X4: return {attr.Location, K::Float, 4u};
        default: return {attr.Location, K::None, 0u};
    }
}

}  // namespace

LuisaProgramObject::LuisaProgramObject(
    LuisaShaderRuntime& runtime,
    radray::string id,
    compiler::LuisaCompiledArtifact artifact,
    radray::unique_ptr<radray::gpu::Shader> primary,
    radray::unique_ptr<radray::gpu::Shader> secondary,
    radray::IntrusivePtr<radray::GpuBuffer> constantUbo,
    radray::shared_ptr<radray::gpu::BindingGroupLayout> group0Layout,
    radray::gpu::BindingGroupLayout* bindlessBufferLayout,
    radray::gpu::BindingGroupLayout* bindlessTex2DLayout,
    radray::gpu::BindingGroupLayout* bindlessTex3DLayout,
    radray::unique_ptr<radray::gpu::PipelineLayout> pipelineLayout,
    uint64_t globalAlignment,
    uint64_t globalStride)
    : _runtime(runtime),
      _id(std::move(id)),
      _artifact(std::move(artifact)),
      _primary(std::move(primary)),
      _secondary(std::move(secondary)),
      _constantUbo(std::move(constantUbo)),
      _group0Layout(std::move(group0Layout)),
      _bindlessBufferLayout(bindlessBufferLayout),
      _bindlessTex2DLayout(bindlessTex2DLayout),
      _bindlessTex3DLayout(bindlessTex3DLayout),
      _pipelineLayout(std::move(pipelineLayout)),
      _globalAlignment(globalAlignment),
      _globalStride(globalStride) {}

radray::unique_ptr<LuisaProgramObject> LuisaProgramObject::Create(
    LuisaShaderRuntime& runtime,
    std::string_view id,
    compiler::LuisaCompiledArtifact artifact) {
    std::string layoutErr;
    if (!artifact.ValidateLayout(&layoutErr)) {
        RADRAY_ERR_LOG("Invalid Luisa artifact '{}': {}", id, layoutErr);
        return {};
    }
    auto& device = runtime.Device();
    const bool isCompute = artifact.Kind == compiler::LuisaArtifactKind::Compute;
    const auto blobCategory = artifact.D3D12 ? radray::gpu::ShaderBlobCategory::DXIL
                                             : radray::gpu::ShaderBlobCategory::SPIRV;
    const radray::gpu::ShaderStages stages = isCompute
                                                 ? radray::gpu::ShaderStages{radray::gpu::ShaderStage::Compute}
                                                 : (radray::gpu::ShaderStage::Vertex | radray::gpu::ShaderStage::Pixel);

    auto primary = device.CreateShader({
                                           .Source = artifact.PrimaryCode,
                                           .Category = blobCategory,
                                           .Stages = isCompute ? radray::gpu::ShaderStage::Compute : radray::gpu::ShaderStage::Vertex,
                                       })
                       .Release();
    if (!primary) {
        RADRAY_ERR_LOG("Failed creating primary shader for Luisa program '{}'", id);
        return {};
    }

    radray::unique_ptr<radray::gpu::Shader> secondary;
    if (!isCompute) {
        secondary = device.CreateShader({
                                            .Source = artifact.SecondaryCode,
                                            .Category = blobCategory,
                                            .Stages = radray::gpu::ShaderStage::Pixel,
                                        })
                        .Release();
        if (!secondary) {
            RADRAY_ERR_LOG("Failed creating fragment shader for Luisa program '{}'", id);
            return {};
        }
    }

    radray::IntrusivePtr<radray::GpuBuffer> constantUbo;
    if (!artifact.ConstantUboData.empty()) {
        const uint64_t cbAlign = std::max<uint64_t>(16u, runtime.Caps().CBufferOffsetAlignment);
        const uint64_t uboSize = AlignUp(artifact.ConstantUboData.size(), cbAlign);
        auto buffer = radray::GpuBuffer::Create(device, {
                                                            .Size = uboSize,
                                                            .Usage = radray::gpu::BufferUse::CBuffer | radray::gpu::BufferUse::MapWrite,
                                                            .Memory = radray::GpuBufferMemory::HostUpload,
                                                        });
        if (!buffer) {
            RADRAY_ERR_LOG("Failed allocating constant UBO ({} bytes) for Luisa program '{}'", uboSize, id);
            return {};
        }
        constantUbo = buffer.Release();
        auto* mapped = constantUbo->GetBuffer()->GetMappedData().Get();
        if (!mapped) {
            RADRAY_ERR_LOG("Constant UBO is not host-mapped for Luisa program '{}'", id);
            return {};
        }
        std::memset(mapped, 0, static_cast<size_t>(uboSize));
        std::memcpy(mapped, artifact.ConstantUboData.data(), artifact.ConstantUboData.size());
        if (!constantUbo->GetBuffer()->FlushMappedRange({0, uboSize})) {
            RADRAY_ERR_LOG("Failed flushing constant UBO for Luisa program '{}'", id);
            return {};
        }
    }

    radray::shared_ptr<radray::gpu::BindingGroupLayout> group0Layout;
    if (!artifact.Group0Bindings.empty()) {
        radray::vector<radray::gpu::BindingDescriptor> descriptors;
        descriptors.reserve(artifact.Group0Bindings.size());
        for (const auto& slot : artifact.Group0Bindings) {
            const auto [kind, regClass] = MapBindingRole(slot.Role);
            radray::gpu::BindingDescriptor desc{};
            desc.BindingId = slot.BindingId;
            desc.Kind = kind;
            desc.Count = 1u;
            desc.Stages = stages;
            desc.D3D12 = radray::gpu::D3D12BindingDescriptor{
                regClass, slot.RegisterOrBinding, slot.SpaceOrSet, radray::gpu::D3D12BufferPlacement::Table};
            desc.Vulkan = radray::gpu::VulkanBindingDescriptor{
                slot.SpaceOrSet, slot.RegisterOrBinding, radray::gpu::VulkanBufferDescriptorPlacement::Regular};
            descriptors.push_back(desc);
        }
        group0Layout = device.CreateBindingGroupLayout({descriptors}).Release();
        if (!group0Layout) {
            RADRAY_ERR_LOG("Failed creating Group 0 binding layout for Luisa program '{}'", id);
            return {};
        }
    }

    radray::gpu::BindingGroupLayout* bindlessBufferLayout = nullptr;
    radray::gpu::BindingGroupLayout* bindlessTex2DLayout = nullptr;
    radray::gpu::BindingGroupLayout* bindlessTex3DLayout = nullptr;
    if (artifact.BindlessBufferHeapSpace != compiler::kLuisaInvalidIndex) {
        bindlessBufferLayout = runtime.BindlessGroupLayout(
            radray::gpu::BindingKind::RawBuffer, isCompute, artifact.BindlessBufferHeapSpace);
        if (!bindlessBufferLayout) return {};
    }
    if (artifact.BindlessTex2DHeapSpace != compiler::kLuisaInvalidIndex) {
        bindlessTex2DLayout = runtime.BindlessGroupLayout(
            radray::gpu::BindingKind::Texture, isCompute, artifact.BindlessTex2DHeapSpace);
        if (!bindlessTex2DLayout) return {};
    }
    if (artifact.BindlessTex3DHeapSpace != compiler::kLuisaInvalidIndex) {
        bindlessTex3DLayout = runtime.BindlessGroupLayout(
            radray::gpu::BindingKind::Texture, isCompute, artifact.BindlessTex3DHeapSpace);
        if (!bindlessTex3DLayout) return {};
    }

    radray::InlineVector<radray::gpu::PipelineLayoutGroupDescriptor, 5> groups;
    if (group0Layout) {
        groups.push_back({0u, group0Layout.get()});
    }
    if (artifact.HasSamplerHeap) {
        groups.push_back({1u, runtime.SamplerGroupLayout(isCompute)});
    }
    if (bindlessBufferLayout) {
        groups.push_back({2u, bindlessBufferLayout});
    }
    if (bindlessTex2DLayout) {
        groups.push_back({3u, bindlessTex2DLayout});
    }
    if (bindlessTex3DLayout) {
        groups.push_back({4u, bindlessTex3DLayout});
    }
    radray::InlineVector<radray::gpu::PushConstantDescriptor, 1> pushes;
    if (artifact.PushConstantBytes > 0u) {
        pushes.push_back(radray::gpu::PushConstantDescriptor{
            .PushId = 0u,
            .Size = artifact.PushConstantBytes,
            .Stages = stages,
            .D3D12 = radray::gpu::PushConstantDescriptor::D3D12Location{0u, 0u},
            .Vulkan = radray::gpu::PushConstantDescriptor::VulkanLocation{0u},
        });
    }
    auto pipelineLayout = device.CreatePipelineLayout({groups, pushes}).Release();
    if (!pipelineLayout) {
        RADRAY_ERR_LOG("Failed creating pipeline layout for Luisa program '{}'", id);
        return {};
    }

    const uint64_t storageAlign = std::max<uint64_t>(4u, runtime.Caps().StorageBufferOffsetAlignment);
    uint64_t globalAlignment = 16u;
    uint64_t globalStride = 0u;
    if (artifact.GlobalBlockBytes > 0u) {
        globalAlignment = artifact.GlobalIsRawBuffer
                              ? std::max<uint64_t>(16u, storageAlign)
                              : std::lcm<uint64_t>(storageAlign, artifact.GlobalBlockBytes);
        globalStride = AlignUp(artifact.GlobalBlockBytes, globalAlignment);
    }

    // Release bytecode buffers once GPU shader objects are created.
    artifact.PrimaryCode.clear();
    artifact.PrimaryCode.shrink_to_fit();
    artifact.SecondaryCode.clear();
    artifact.SecondaryCode.shrink_to_fit();

    return radray::unique_ptr<LuisaProgramObject>(new LuisaProgramObject(
        runtime,
        radray::string{id.data(), id.size()},
        std::move(artifact),
        std::move(primary),
        std::move(secondary),
        std::move(constantUbo),
        std::move(group0Layout),
        bindlessBufferLayout,
        bindlessTex2DLayout,
        bindlessTex3DLayout,
        std::move(pipelineLayout),
        globalAlignment,
        globalStride));
}

const compiler::LuisaCompiledArtifact& LuisaProgramObject::Artifact() const noexcept { return _artifact; }
radray::gpu::PipelineLayout* LuisaProgramObject::Layout() const noexcept { return _pipelineLayout.get(); }
const radray::shared_ptr<radray::gpu::BindingGroupLayout>& LuisaProgramObject::Group0Layout() const noexcept {
    return _group0Layout;
}
radray::gpu::BindingGroupLayout* LuisaProgramObject::BindlessBufferLayout() const noexcept {
    return _bindlessBufferLayout;
}
radray::gpu::BindingGroupLayout* LuisaProgramObject::BindlessTex2DLayout() const noexcept {
    return _bindlessTex2DLayout;
}
radray::gpu::BindingGroupLayout* LuisaProgramObject::BindlessTex3DLayout() const noexcept {
    return _bindlessTex3DLayout;
}
radray::GpuBuffer* LuisaProgramObject::ConstantUbo() const noexcept { return _constantUbo.Get(); }
uint64_t LuisaProgramObject::GlobalSliceAlignment() const noexcept { return _globalAlignment; }
uint64_t LuisaProgramObject::GlobalSliceStride() const noexcept { return _globalStride; }
LuisaShaderRuntime& LuisaProgramObject::Runtime() const noexcept { return _runtime; }

radray::gpu::GraphicsPipelineState* LuisaProgramObject::Graphics(const LuisaGraphicsKey& key) {
    if (_artifact.Kind != compiler::LuisaArtifactKind::Raster) return nullptr;
    for (const auto& [cachedKey, pipeline] : _graphics) {
        if (cachedKey == key) return pipeline.get();
    }
    radray::InlineVector<uint8_t, 8> colorClasses;
    colorClasses.reserve(key.ColorTargets.size());
    for (const auto& target : key.ColorTargets) {
        colorClasses.push_back(MapColorNumericClass(target.Format));
    }
    radray::InlineVector<compiler::LuisaVertexInputAttr, 16> vertexAttrs;
    vertexAttrs.reserve(key.VertexAttributes.size());
    for (const auto& attr : key.VertexAttributes) {
        vertexAttrs.push_back(MapVertexInputAttr(attr));
    }
    std::string ifaceErr;
    if (!_artifact.ValidateRasterInterface(colorClasses, vertexAttrs, &ifaceErr)) {
        RADRAY_ERR_LOG("Graphics PSO interface mismatch for Luisa program '{}': {}", _id, ifaceErr);
        return nullptr;
    }
    radray::gpu::GraphicsPipelineStateDescriptor desc{};
    desc.PipelineLayout = _pipelineLayout.get();
    desc.VS = radray::gpu::ShaderEntry{_primary.get(), "main"};
    desc.PS = radray::gpu::ShaderEntry{_secondary.get(), "main"};
    desc.VertexInput = {key.VertexLayouts, key.VertexAttributes};
    desc.Primitive = key.Primitive;
    desc.DepthStencil = key.DepthStencil;
    desc.MultiSample = key.MultiSample;
    desc.ColorTargets = key.ColorTargets;
    desc.Cache = _runtime.PipelineCache();

    radray::unique_ptr<radray::gpu::GraphicsPipelineState> created;
    if (key.TiledLayout && key.TiledLayout->IsNativeTiled()) {
        created = key.TiledLayout->CreatePipeline(desc, key.TiledStageIndex).Release();
    } else {
        created = _runtime.Device().CreateGraphicsPipelineState(desc).Release();
    }
    if (!created) {
        RADRAY_ERR_LOG("Failed creating graphics PSO for Luisa program '{}'", _id);
        return nullptr;
    }
    auto* raw = created.get();
    _graphics.emplace_back(key, std::move(created));
    return raw;
}

radray::gpu::ComputePipelineState* LuisaProgramObject::Compute() {
    if (_artifact.Kind != compiler::LuisaArtifactKind::Compute) return nullptr;
    if (_compute) return _compute.get();
    radray::gpu::ComputePipelineStateDescriptor desc{};
    desc.PipelineLayout = _pipelineLayout.get();
    desc.CS = radray::gpu::ShaderEntry{_primary.get(), "main"};
    desc.Cache = _runtime.PipelineCache();
    _compute = _runtime.Device().CreateComputePipelineState(desc).Release();
    if (!_compute) {
        RADRAY_ERR_LOG("Failed creating compute PSO for Luisa program '{}'", _id);
        return nullptr;
    }
    return _compute.get();
}

LuisaShaderRuntime::LuisaShaderRuntime(
    radray::DeviceContext& device,
    const DeviceCaps& caps,
    radray::string cacheDir,
    compiler::LuisaTargetConfig target,
    radray::unique_ptr<radray::gpu::BindingGroupLayout> graphicsSamplerLayout,
    radray::unique_ptr<radray::gpu::BindingGroupLayout> computeSamplerLayout)
    : _device(device.GetDevice()),
      _caps(caps),
      _pipelineCache(device.GetPipelineCache().Get()),
      _cacheDir(std::move(cacheDir)),
      _target(target),
      _graphicsSamplerLayout(std::move(graphicsSamplerLayout)),
      _computeSamplerLayout(std::move(computeSamplerLayout)) {}

radray::unique_ptr<LuisaShaderRuntime> LuisaShaderRuntime::Create(
    radray::DeviceContext& device,
    const DeviceCaps& caps,
    std::string_view cacheDir) {
    auto& gpuDevice = device.GetDevice();
    const auto makeSamplerLayout = [&](radray::gpu::ShaderStages stages) {
        radray::gpu::BindingDescriptor binding{};
        binding.BindingId = 0u;
        binding.Kind = radray::gpu::BindingKind::Sampler;
        binding.Count = 16u;
        binding.Stages = stages;
        binding.D3D12 = radray::gpu::D3D12BindingDescriptor{
            radray::gpu::BindingRegisterClass::Sampler, 0u, 1u, radray::gpu::D3D12BufferPlacement::Table};
        binding.Vulkan = radray::gpu::VulkanBindingDescriptor{
            1u, 0u, radray::gpu::VulkanBufferDescriptorPlacement::Regular};
        return gpuDevice.CreateBindingGroupLayout({std::span{&binding, 1u}}).Release();
    };
    auto gfxLayout = makeSamplerLayout(radray::gpu::ShaderStage::Vertex | radray::gpu::ShaderStage::Pixel);
    auto cmpLayout = makeSamplerLayout(radray::gpu::ShaderStage::Compute);
    if (!gfxLayout || !cmpLayout) {
        RADRAY_ERR_LOG("Failed creating Luisa shared 16-sampler binding group layouts");
        return {};
    }
    return radray::unique_ptr<LuisaShaderRuntime>(new LuisaShaderRuntime(
        device,
        caps,
        radray::string{cacheDir.data(), cacheDir.size()},
        BuildTargetConfig(gpuDevice, caps),
        std::move(gfxLayout),
        std::move(cmpLayout)));
}

radray::gpu::Device& LuisaShaderRuntime::Device() const noexcept { return _device; }
const DeviceCaps& LuisaShaderRuntime::Caps() const noexcept { return _caps; }
radray::gpu::PipelineCache* LuisaShaderRuntime::PipelineCache() const noexcept { return _pipelineCache; }
const compiler::LuisaTargetConfig& LuisaShaderRuntime::TargetConfig() const noexcept { return _target; }

radray::gpu::BindingGroupLayout* LuisaShaderRuntime::SamplerGroupLayout(bool compute) const noexcept {
    return compute ? _computeSamplerLayout.get() : _graphicsSamplerLayout.get();
}

bool LuisaShaderRuntime::ProbeBindlessBufferStage(bool compute) {
    if (!_caps.DescriptorIndexing || _caps.MaxBindlessBufferDescriptors < kMaxBindlessDescriptors) {
        RADRAY_WARN_LOG(
            "Luisa {} bindless buffer heap unsupported by device capabilities (DescriptorIndexing={}, MaxBindlessBufferDescriptors={}, required={})",
            compute ? "compute" : "graphics",
            _caps.DescriptorIndexing,
            _caps.MaxBindlessBufferDescriptors,
            kMaxBindlessDescriptors);
        return false;
    }

    const radray::gpu::ShaderStages stages = compute
                                                 ? radray::gpu::ShaderStages{radray::gpu::ShaderStage::Compute}
                                                 : (radray::gpu::ShaderStage::Vertex | radray::gpu::ShaderStage::Pixel);
    auto* samplerLayout = SamplerGroupLayout(compute);
    if (!samplerLayout) return false;

    // Match Titan's worst-case Group 0 descriptor envelope alongside the 4096-descriptor
    // variable-count bindless buffer heap so Vulkan ValidateLayoutLimits and driver checks
    // verify maxBoundDescriptorSets, maxVariableDescriptorCount, and per-stage / aggregate
    // storage-buffer and resource limits before startup lock commits.
    radray::vector<radray::gpu::BindingDescriptor> group0Bindings;
    const auto addGroup0 = [&](uint32_t bindingId,
                               radray::gpu::BindingKind kind,
                               radray::gpu::BindingRegisterClass regClass,
                               uint32_t dxReg) {
        radray::gpu::BindingDescriptor desc{};
        desc.BindingId = bindingId;
        desc.Kind = kind;
        desc.Count = 1u;
        desc.Stages = stages;
        desc.D3D12 = radray::gpu::D3D12BindingDescriptor{
            regClass, dxReg, 0u, radray::gpu::D3D12BufferPlacement::Table};
        desc.Vulkan = radray::gpu::VulkanBindingDescriptor{
            0u, bindingId, radray::gpu::VulkanBufferDescriptorPlacement::Regular};
        group0Bindings.push_back(desc);
    };
    if (compute) {
        // Compute envelope: TitanVsmCull360 (10 storage buffers) + TitanVisBufferResolve (4 SRV + 5 UAV textures).
        addGroup0(0u, radray::gpu::BindingKind::RawBuffer, radray::gpu::BindingRegisterClass::SRV, 0u);
        for (uint32_t i = 0u; i < 5u; ++i) {
            addGroup0(1u + i, radray::gpu::BindingKind::StructuredBuffer, radray::gpu::BindingRegisterClass::SRV, 1u + i);
        }
        for (uint32_t i = 0u; i < 4u; ++i) {
            addGroup0(6u + i, radray::gpu::BindingKind::RWStructuredBuffer, radray::gpu::BindingRegisterClass::UAV, i);
        }
        for (uint32_t i = 0u; i < 4u; ++i) {
            addGroup0(10u + i, radray::gpu::BindingKind::Texture, radray::gpu::BindingRegisterClass::SRV, 6u + i);
        }
        for (uint32_t i = 0u; i < 5u; ++i) {
            addGroup0(14u + i, radray::gpu::BindingKind::RWTexture, radray::gpu::BindingRegisterClass::UAV, 4u + i);
        }
    } else {
        // Graphics envelope: TitanHdrForward / TitanVisBufferCutout (3 storage buffers + 6 sampled textures).
        addGroup0(0u, radray::gpu::BindingKind::RawBuffer, radray::gpu::BindingRegisterClass::SRV, 0u);
        addGroup0(1u, radray::gpu::BindingKind::StructuredBuffer, radray::gpu::BindingRegisterClass::SRV, 1u);
        addGroup0(2u, radray::gpu::BindingKind::StructuredBuffer, radray::gpu::BindingRegisterClass::SRV, 2u);
        for (uint32_t i = 0u; i < 6u; ++i) {
            addGroup0(3u + i, radray::gpu::BindingKind::Texture, radray::gpu::BindingRegisterClass::SRV, 3u + i);
        }
    }

    auto group0 = _device.CreateBindingGroupLayout({group0Bindings}).Release();
    if (!group0) {
        RADRAY_WARN_LOG("Device rejected mandatory {} Group 0 layout during bindless startup probe",
                        compute ? "compute" : "graphics");
        return false;
    }

    radray::gpu::BindingDescriptor bindlessBinding{};
    bindlessBinding.BindingId = 0u;
    bindlessBinding.Kind = radray::gpu::BindingKind::RawBuffer;
    bindlessBinding.Count = kMaxBindlessDescriptors;
    bindlessBinding.Stages = stages;
    bindlessBinding.D3D12 = radray::gpu::D3D12BindingDescriptor{
        radray::gpu::BindingRegisterClass::SRV, 0u, 2u, radray::gpu::D3D12BufferPlacement::Table};
    bindlessBinding.Vulkan = radray::gpu::VulkanBindingDescriptor{
        2u, 0u, radray::gpu::VulkanBufferDescriptorPlacement::Regular};
    bindlessBinding.Flags = radray::gpu::BindingFlags{radray::gpu::BindingFlag::PartiallyBound} |
                            radray::gpu::BindingFlag::VariableCount;
    auto bindlessLayout = _device.CreateBindingGroupLayout({std::span{&bindlessBinding, 1u}}).Release();
    if (!bindlessLayout) {
        RADRAY_WARN_LOG(
            "Device rejected mandatory {} bindless buffer layout ({} descriptors)",
            compute ? "compute" : "graphics",
            kMaxBindlessDescriptors);
        return false;
    }

    const std::array<radray::gpu::PipelineLayoutGroupDescriptor, 3> groups{{
        {0u, group0.get()},
        {1u, samplerLayout},
        {2u, bindlessLayout.get()},
    }};
    const radray::gpu::PushConstantDescriptor push{
        .PushId = 0u,
        .Size = 16u,
        .Stages = stages,
        .D3D12 = radray::gpu::PushConstantDescriptor::D3D12Location{0u, 0u},
        .Vulkan = radray::gpu::PushConstantDescriptor::VulkanLocation{0u},
    };
    auto pipelineLayout = _device.CreatePipelineLayout({groups, std::span{&push, 1u}}).Release();
    if (!pipelineLayout) {
        RADRAY_WARN_LOG(
            "Device rejected mandatory {} bindless pipeline layout ({} descriptors)",
            compute ? "compute" : "graphics",
            kMaxBindlessDescriptors);
        return false;
    }
    return true;
}

bool LuisaShaderRuntime::ValidateGraphicsBindlessBufferSupport() {
    if (_graphicsBindlessBufferSupported.has_value()) {
        return *_graphicsBindlessBufferSupported;
    }
    const bool supported = ProbeBindlessBufferStage(false);
    _graphicsBindlessBufferSupported = supported;
    return supported;
}

bool LuisaShaderRuntime::ValidateComputeBindlessBufferSupport() {
    if (_computeBindlessBufferSupported.has_value()) {
        return *_computeBindlessBufferSupported;
    }
    const bool supported = ProbeBindlessBufferStage(true);
    _computeBindlessBufferSupported = supported;
    return supported;
}

bool LuisaShaderRuntime::ValidateBindlessBufferSupport() {
    return ValidateGraphicsBindlessBufferSupport() && ValidateComputeBindlessBufferSupport();
}

bool LuisaShaderRuntime::ValidateIndependentBlendSupport() {
    if (_independentBlendSupported.has_value()) {
        return *_independentBlendSupported;
    }
    if (_caps.MaxColorAttachments < 2u) {
        RADRAY_WARN_LOG(
            "Independent per-target blending unavailable: MaxColorAttachments={} < 2",
            _caps.MaxColorAttachments);
        _independentBlendSupported = false;
        return false;
    }
    auto program = Acquire(shaders::TerrainTranslucentHdrShaderDesc(3u));
    if (!program) {
        RADRAY_WARN_LOG("Independent per-target blending startup probe failed acquiring 2-target HDR translucent shader");
        _independentBlendSupported = false;
        return false;
    }
    LuisaGraphicsKey key{};
    key.Primitive.FaceClockwise = radray::gpu::FrontFace::CW;
    key.Primitive.Cull = radray::gpu::CullMode::Back;
    SetPolygonMode(key.Primitive, _caps.NarrowQuadrilateralLines, false);
    key.ColorTargets.push_back(radray::gpu::ColorTargetState::Default(radray::gpu::TextureFormat::RGBA16_FLOAT));
    key.ColorTargets.push_back(radray::gpu::ColorTargetState::Default(radray::gpu::TextureFormat::R8_UNORM));
    using radray::gpu::BlendFactor;
    using radray::gpu::BlendOperation;
    key.ColorTargets[0].Blend = radray::gpu::BlendState{
        {BlendFactor::SrcAlpha, BlendFactor::OneMinusSrcAlpha, BlendOperation::Add},
        {BlendFactor::One, BlendFactor::OneMinusSrcAlpha, BlendOperation::Add}};
    key.DepthStencil = radray::gpu::DepthStencilState{
        .Format = radray::gpu::TextureFormat::D32_FLOAT,
        .DepthCompare = radray::gpu::CompareFunction::GreaterEqual};
    key.DepthStencil->DepthTestEnable = true;
    key.DepthStencil->DepthWriteEnable = true;
    key.VertexLayouts.push_back({0u, sizeof(TerrainHeader), radray::gpu::VertexStepMode::Instance});
    key.VertexAttributes.push_back({0u, 0u, "ATTR", 0u, radray::gpu::VertexFormat::SINT32X3, 0u});
    key.VertexAttributes.push_back({0u, 12u, "ATTR", 1u, radray::gpu::VertexFormat::FLOAT32, 1u});
    key.VertexAttributes.push_back({0u, 16u, "ATTR", 2u, radray::gpu::VertexFormat::UINT32X3, 2u});

    const bool supported = program.Graphics(key) != nullptr;
    if (!supported) {
        RADRAY_WARN_LOG(
            "Device rejected Titan 2-target independent blending PSO (RGBA16_FLOAT blended + R8_UNORM unblended)");
    }
    _independentBlendSupported = supported;
    return supported;
}

radray::gpu::BindingGroupLayout* LuisaShaderRuntime::BindlessGroupLayout(
    radray::gpu::BindingKind kind,
    bool compute,
    uint32_t spaceOrSet) {
    if (kind == radray::gpu::BindingKind::RawBuffer) {
        const bool stageSupported = compute ? ValidateComputeBindlessBufferSupport() : ValidateGraphicsBindlessBufferSupport();
        if (!stageSupported) {
            RADRAY_ERR_LOG(
                "Luisa {} bindless buffer group layout rejected by startup support probe",
                compute ? "compute" : "graphics");
            return nullptr;
        }
    } else if (!_caps.DescriptorIndexing || _caps.MaxBindlessBufferDescriptors < kMaxBindlessDescriptors) {
        RADRAY_ERR_LOG(
            "Luisa bindless binding group layout requires DescriptorIndexing and >= {} descriptors (caps: indexing={}, max={})",
            kMaxBindlessDescriptors,
            _caps.DescriptorIndexing,
            _caps.MaxBindlessBufferDescriptors);
        return nullptr;
    }
    for (const auto& entry : _bindlessLayouts) {
        if (entry.Kind == kind && entry.Compute == compute && entry.SpaceOrSet == spaceOrSet) {
            return entry.Layout.get();
        }
    }
    radray::gpu::BindingDescriptor binding{};
    binding.BindingId = 0u;
    binding.Kind = kind;
    binding.Count = kMaxBindlessDescriptors;
    binding.Stages = compute
                         ? radray::gpu::ShaderStages{radray::gpu::ShaderStage::Compute}
                         : (radray::gpu::ShaderStage::Vertex | radray::gpu::ShaderStage::Pixel);
    binding.D3D12 = radray::gpu::D3D12BindingDescriptor{
        radray::gpu::BindingRegisterClass::SRV, 0u, spaceOrSet, radray::gpu::D3D12BufferPlacement::Table};
    binding.Vulkan = radray::gpu::VulkanBindingDescriptor{
        spaceOrSet, 0u, radray::gpu::VulkanBufferDescriptorPlacement::Regular};
    binding.Flags = radray::gpu::BindingFlags{radray::gpu::BindingFlag::PartiallyBound} |
                    radray::gpu::BindingFlag::VariableCount;
    auto layout = _device.CreateBindingGroupLayout({std::span{&binding, 1u}}).Release();
    if (!layout) {
        RADRAY_ERR_LOG("Failed creating Luisa bindless binding group layout (kind={}, space={})",
                       static_cast<uint32_t>(kind), spaceOrSet);
        return nullptr;
    }
    auto* raw = layout.get();
    _bindlessLayouts.push_back({kind, compute, spaceOrSet, std::move(layout)});
    return raw;
}

radray::gpu::ShaderParameterSet* LuisaShaderRuntime::AcquireBindlessSet(
    radray::FrameSlot& slot,
    radray::gpu::BindingGroupLayout* layout,
    uint32_t requiredCount) {
    if (!layout || requiredCount == 0u || requiredCount > kMaxBindlessDescriptors) {
        RADRAY_ERR_LOG("Invalid bindless parameter set request (layout={}, count={})",
                       layout != nullptr, requiredCount);
        return nullptr;
    }
    const uint32_t slotIndex = slot.GetIndex();
    const uint64_t frameId = slot.GetFrameId();
    BindlessSlotPool* pool = nullptr;
    for (auto& existing : _bindlessSlotPools) {
        if (existing.SlotIndex == slotIndex && existing.Layout == layout) {
            pool = &existing;
            break;
        }
    }
    if (!pool) {
        pool = &_bindlessSlotPools.emplace_back(BindlessSlotPool{slotIndex, layout, frameId, 0u, {}});
    }
    if (pool->FrameId != frameId) {
        pool->FrameId = frameId;
        pool->UsedInFrame = 0u;
    }
    const uint32_t targetCapacity = std::clamp(
        std::bit_ceil(std::max<uint32_t>(64u, requiredCount)),
        64u,
        kMaxBindlessDescriptors);
    const size_t entryIndex = pool->UsedInFrame;
    if (entryIndex < pool->Sets.size()) {
        auto& entry = pool->Sets[entryIndex];
        if (entry.Set && entry.Capacity >= requiredCount) {
            entry.Set->ResetBindingsForReuse();
            ++pool->UsedInFrame;
            return entry.Set.get();
        }
        auto created = _device.CreateShaderParameterSet({layout, targetCapacity}).Release();
        if (!created) {
            RADRAY_ERR_LOG("Failed growing bindless parameter set to {} descriptors (slot={})",
                           targetCapacity, slotIndex);
            return nullptr;
        }
        entry.Set = std::move(created);
        entry.Capacity = targetCapacity;
        ++pool->UsedInFrame;
        return entry.Set.get();
    }
    auto created = _device.CreateShaderParameterSet({layout, targetCapacity}).Release();
    if (!created) {
        RADRAY_ERR_LOG("Failed allocating bindless parameter set ({} descriptors, slot={})",
                       targetCapacity, slotIndex);
        return nullptr;
    }
    auto* raw = created.get();
    pool->Sets.push_back(BindlessSetEntry{targetCapacity, std::move(created)});
    ++pool->UsedInFrame;
    return raw;
}

radray::gpu::ShaderParameterSet* LuisaShaderRuntime::BuildSamplerSet(bool compute, size_t tierIndex) {
    auto& slot = compute ? _samplerTiers[tierIndex].Compute : _samplerTiers[tierIndex].Graphics;
    if (slot) return slot.get();
    auto set = _device.CreateShaderParameterSet({SamplerGroupLayout(compute)}).Release();
    if (!set) {
        RADRAY_ERR_LOG("Failed allocating persistent Luisa 16-sampler parameter set (tier {})", tierIndex);
        return nullptr;
    }
    const bool supportsAniso = _caps.SamplerAnisotropy;
    const uint32_t tierAniso = kAnisoTiers[tierIndex];
    for (uint32_t code = 0; code < 16u; ++code) {
        auto* sampler = _device.GetOrCreateSampler(DecodeLuisaSampler(code, tierAniso, supportsAniso)).Get();
        if (!sampler || !set->Set(0u, code, sampler)) {
            RADRAY_ERR_LOG("Failed populating Luisa sampler slot {} (tier {})", code, tierIndex);
            return nullptr;
        }
    }
    if (!set->FlushWrites()) {
        RADRAY_ERR_LOG("Failed flushing Luisa 16-sampler parameter set (tier {})", tierIndex);
        return nullptr;
    }
    slot = std::move(set);
    return slot.get();
}

radray::gpu::ShaderParameterSet* LuisaShaderRuntime::SamplerSet(bool compute, uint32_t requestedAnisotropy) {
    const size_t tier = SelectAnisotropyTier(
        requestedAnisotropy,
        _caps.MaxSamplerAnisotropy,
        _caps.SamplerAnisotropy);
    return BuildSamplerSet(compute, tier);
}

LuisaProgramObject* LuisaShaderRuntime::AcquireProgram(
    std::string_view id,
    compiler::LuisaCompileFn compile,
    bool compute) {
    const radray::string keyStr{id.data(), id.size()};
    if (const auto it = _programs.find(keyStr); it != _programs.end()) {
        return it->second.get();
    }
    if (!compile) {
        RADRAY_ERR_LOG("Missing compile entry point for Luisa shader '{}'", id);
        return nullptr;
    }
    const auto cacheKey = compiler::ComputeLuisaCacheKey(id, _target);
    compiler::LuisaCompiledArtifact artifact{};
    std::string cacheErr;
    bool loaded = false;
    if (!_cacheDir.empty()) {
        loaded = compiler::LoadLuisaArtifactFromDisk(
            std::string_view{_cacheDir.data(), _cacheDir.size()}, cacheKey, artifact, &cacheErr);
        if (loaded) {
            ++_diskHits;
        } else {
            ++_diskMisses;
            if (!cacheErr.empty()) {
                RADRAY_WARN_LOG("Ignoring invalid Luisa shader cache for '{}': {}", id, cacheErr);
            }
        }
    }
    if (!loaded) {
        std::string compileErr;
        if (!compile(_target, artifact, compileErr)) {
            RADRAY_ERR_LOG("Failed compiling Luisa shader '{}': {}", id, compileErr);
            return nullptr;
        }
        if (!_cacheDir.empty()) {
            std::string saveErr;
            if (!compiler::SaveLuisaArtifactToDisk(
                    std::string_view{_cacheDir.data(), _cacheDir.size()}, cacheKey, artifact, &saveErr)) {
                RADRAY_WARN_LOG("Failed persisting Luisa shader cache for '{}': {}", id, saveErr);
            }
        }
    }
    const auto expectedKind = compute ? compiler::LuisaArtifactKind::Compute : compiler::LuisaArtifactKind::Raster;
    if (artifact.Kind != expectedKind) {
        RADRAY_ERR_LOG("Luisa shader '{}' artifact kind mismatch", id);
        return nullptr;
    }
    auto object = LuisaProgramObject::Create(*this, id, std::move(artifact));
    if (!object) return nullptr;
    auto* raw = object.get();
    _programs.emplace(keyStr, std::move(object));
    return raw;
}

bool LuisaShaderRuntime::SupportsWireframe() {
    auto program = Acquire(shaders::ImmediateOutputShaderDesc());
    if (!program) return false;
    LuisaGraphicsKey key{};
    SetPolygonMode(key.Primitive, _caps.NarrowQuadrilateralLines, true);
    key.Primitive.Cull = radray::gpu::CullMode::None;
    key.ColorTargets.push_back(radray::gpu::ColorTargetState::Default(radray::gpu::TextureFormat::RGBA8_UNORM));
    return program.Graphics(key) != nullptr;
}

uint64_t LuisaShaderRuntime::DiskCacheHits() const noexcept { return _diskHits; }
uint64_t LuisaShaderRuntime::DiskCacheMisses() const noexcept { return _diskMisses; }

}  // namespace luciora
