#include <raynium/shader/srp_shader_library.h>

#include <algorithm>

#include <radray/logger.h>
#include <radray/runtime/frame_slot.h>
#include <radray/runtime/gpu_device.h>

namespace raynium {
namespace {
uint32_t VertexComponents(radray::gpu::VertexFormat format) noexcept {
    using F = radray::gpu::VertexFormat;
    switch (format) {
        case F::FLOAT32:
        case F::UINT32:
        case F::SINT32: return 1;
        case F::FLOAT16X2:
        case F::FLOAT32X2:
        case F::UINT8X2:
        case F::UINT16X2:
        case F::UINT32X2:
        case F::SINT8X2:
        case F::SINT16X2:
        case F::SINT32X2:
        case F::UNORM8X2:
        case F::UNORM16X2:
        case F::SNORM8X2:
        case F::SNORM16X2: return 2;
        case F::FLOAT32X3:
        case F::UINT32X3:
        case F::SINT32X3: return 3;
        case F::FLOAT16X4:
        case F::FLOAT32X4:
        case F::UINT8X4:
        case F::UINT16X4:
        case F::UINT32X4:
        case F::SINT8X4:
        case F::SINT16X4:
        case F::SINT32X4:
        case F::UNORM8X4:
        case F::UNORM16X4:
        case F::SNORM8X4:
        case F::SNORM16X4: return 4;
        default: return 0;
    }
}
}  // namespace

void SetPolygonMode(radray::gpu::PrimitiveState& primitive, const radray::gpu::Device& device, bool wireframe) noexcept {
    primitive.Poly = wireframe ? radray::gpu::PolygonMode::Line : radray::gpu::PolygonMode::Fill;
    primitive.LineRasterization = wireframe && device.GetCapabilities().Features.NarrowQuadrilateralLines
                                      ? radray::gpu::LineRasterizationMode::RectangularNarrow
                                      : radray::gpu::LineRasterizationMode::Default;
}

std::optional<uint32_t> SrpMaterialPass::FindVariant(std::string_view name) const noexcept {
    const auto& variants = Shader.Get()->GetFamilyDesc().Variants;
    for (uint32_t i = 0; i < variants.size(); ++i)
        if (variants[i].Name == name) return i;
    return std::nullopt;
}

SrpShaderLibrary::SrpShaderLibrary(radray::DeviceContext& device)
    : _device(device.GetDevice()),
      // D3D12 starts with an empty driver library. The runtime PSO cache already retains every state created here.
      _nativeCache(_device.GetBackend() == radray::gpu::GpuBackend::D3D12 ? nullptr : device.GetPipelineCache()),
      _layouts(_device), _pipelines(_device, _assets, _layouts, _nativeCache) {}

radray::shared_ptr<const SrpShaderLibrary::CompiledPack> SrpShaderLibrary::ResolvePack(const radray::shared_ptr<const SrpPackSource>& source) {
    std::erase_if(_packs, [](const auto& pack) { return pack.expired(); });
    for (const auto& weak : _packs) {
        if (auto compiled = weak.lock(); compiled && compiled->Source == source) return compiled;
    }

    const auto& pack = source->Pack;
    constexpr radray::array stages{radray::gpu::ShaderStage::Vertex, radray::gpu::ShaderStage::Pixel, radray::gpu::ShaderStage::Compute};
    const auto backend = _device.GetBackend();
    const auto target = backend == radray::gpu::GpuBackend::Vulkan ? radray::shader::ShaderTarget::SPIRV : radray::shader::ShaderTarget::DXIL;
    radray::vector<radray::ShaderAssetDesc> families(pack.Families.size());
    for (size_t i = 0; i < families.size(); ++i) families[i].Family = pack.Families[i];
    for (const auto& binding : pack.Stages) {
        const auto& code = pack.Bytecode[binding.Bytecode];
        if (code.Target == target)
            families[binding.Family].Stages.push_back({binding.Variant, backend, stages[uint32_t(binding.Stage)], binding.Entry, code.Bytes});
    }
    radray::vector<radray::AssetRef<radray::ShaderAsset>> shaders;
    for (const auto& family : families) {
        auto asset = radray::ShaderAsset::Create(_device, family);
        if (!asset) return {};
        shaders.push_back(_assets.Emplace(std::move(*asset)));
        if (!shaders.back()) return {};
    }
    auto compiled = radray::make_shared<CompiledPack>();
    compiled->Source = source;
    for (const auto& shader : pack.Shaders) {
        MaterialArchetype material{radray::MaterialTagSet(_tags), {}};
        for (const auto& [key, value] : shader.Tags) {
            auto k = _tags.Intern(key);
            auto v = _tags.Intern(value);
            if (!k || !v || !material.Tags.Set(*k, *v)) return {};
        }
        const auto bases = shader.Tags.find("raynium:draw_bases");
        const bool usesDrawBases = bases != shader.Tags.end() && bases->second == "d3d12";
        for (const auto& pass : shader.Passes)
            material.Passes.push_back({pass.LightMode, pass.KeywordMask, pass.RenderState, shaders[pass.Family], {}, usesDrawBases});
        if (!compiled->Materials.emplace(shader.Id, std::move(material)).second) return {};
    }
    _packs.push_back(compiled);
    return compiled;
}

bool SrpShaderLibrary::LoadDefaults(const radray::shared_ptr<const SrpPackSource>& source) {
    _defaults = ResolvePack(source);
    return bool(_defaults);
}

const MaterialArchetype* SrpShaderLibrary::Builtin(std::string_view shader) const noexcept {
    if (!_defaults) return nullptr;
    const auto found = _defaults->Materials.find(shader);
    return found == _defaults->Materials.end() ? nullptr : &found->second;
}

const SrpMaterialPass* SrpShaderLibrary::OutputScaler() {
    if (!_outputScaler) {
        static constexpr uint8_t bytes[]{
#include <raynium/output_shader.inc>
        };
        auto source = radray::make_shared<SrpPackSource>();
        if (!ReadSrpShaderPack(std::as_bytes(std::span{bytes}), source->Pack)) return nullptr;
        _outputScaler = ResolvePack(source);
        if (!_outputScaler) return nullptr;
    }
    return _outputScaler->Materials.at("raynium:output").Find("raynium:immediate", 0);
}

bool SrpShaderLibrary::Replace(std::span<const radray::shared_ptr<const SrpPackSource>> packs) {
    decltype(_materials) next;
    for (const auto& source : packs) {
        auto pack = ResolvePack(source);
        if (!pack) return false;
        for (const auto& [id, material] : pack->Materials) {
            radray::shared_ptr<const MaterialArchetype> ref(pack, &material);
            if (!next.emplace(id, std::move(ref)).second) return false;
        }
    }
    _materials.swap(next);
    return true;
}

void SrpShaderLibrary::Apply(std::span<const MaterialChange> changes, radray::FrameSlot& slot) {
    for (const auto& change : changes) {
        if (const auto* mount = std::get_if<MountShaderPacks>(&change)) {
            if (Replace(mount->Packs))
                _generation = mount->Generation;
            else
                RADRAY_ERR_LOG("Could not materialize reloaded shader packs; retaining previous shader library");
        } else if (const auto* add = std::get_if<RegisterMaterial>(&change)) {
            auto material = _materials.find(add->Shader);
            if (add->Generation == _generation && material != _materials.end()) {
                _registered.emplace(add->Handle, material->second);
            } else {
                _registered.emplace(add->Handle, nullptr);
                RADRAY_ERR_LOG("Cannot register {} from unavailable shader generation {}", add->Shader, add->Generation);
            }
        } else if (const auto* imported = std::get_if<RegisterPackMaterial>(&change)) {
            auto pack = ResolvePack(imported->Source);
            radray::shared_ptr<const MaterialArchetype> material;
            if (pack) {
                auto found = pack->Materials.find(imported->Shader);
                if (found != pack->Materials.end()) material = {pack, &found->second};
            }
            _registered.emplace(imported->Handle, std::move(material));
        } else if (const auto* retain = std::get_if<RetainMaterial>(&change)) {
            auto source = _registered.find(retain->Source);
            if (source == _registered.end()) RADRAY_ABORT("Missing registered source material for pipeline");
            auto material = source->second;
            _registered.emplace(retain->Handle, std::move(material));
        } else {
            _registered.erase(std::get<ReleaseMaterial>(change).Handle);
        }
    }
    if (_assets.HasPendingGarbage()) {
        auto* retired = slot.Emplace<radray::AssetGarbageBatch>();
        _assets.CollectGarbage(*retired);
        _pipelines.RetireInvalidated(slot);
        for (auto it = _customGraphicsPipelines.begin(); it != _customGraphicsPipelines.end();) {
            if (_assets.GetRevision(it->first)) {
                ++it;
                continue;
            }
            slot.Emplace<radray::vector<CustomGraphicsPipeline>>(std::move(it->second));
            it = _customGraphicsPipelines.erase(it);
        }
    }
}

const SrpMaterialPass* MaterialArchetype::Find(std::string_view lightMode, uint64_t mask) const noexcept {
    for (const auto& pass : Passes)
        if (pass.LightMode == lightMode && pass.KeywordMask == mask) return &pass;
    return nullptr;
}

const SrpMaterialPass* SrpShaderLibrary::Find(std::string_view shader, std::string_view lightMode, uint64_t mask) const noexcept {
    auto record = _materials.find(shader);
    return record == _materials.end() ? nullptr : record->second->Find(lightMode, mask);
}

const MaterialArchetype* SrpShaderLibrary::Material(uint64_t handle) const noexcept {
    auto record = _registered.find(handle);
    return record == _registered.end() ? nullptr : record->second.get();
}

const SrpMaterialPass* SrpShaderLibrary::Find(uint64_t handle, std::string_view lightMode, uint64_t mask) const noexcept {
    const auto* material = Material(handle);
    return material ? material->Find(lightMode, mask) : nullptr;
}

radray::Nullable<radray::shared_ptr<radray::GpuPipelineLayout>> SrpShaderLibrary::Layout(const SrpMaterialPass& pass, uint32_t variant) {
    const auto& shader = *pass.Shader.Get();
    const auto iface = shader.GetVariantInterface(variant);
    if (!iface) return nullptr;
    if (pass.VariantLayouts.empty()) pass.VariantLayouts.resize(shader.GetFamilyDesc().Variants.size());
    auto& cached = pass.VariantLayouts[variant];
    if (cached) return cached;

    // RHI parameter sets require every slot in their GPU layout, even within a shared shader family.
    auto desc = shader.GetLayoutDesc();
    for (auto& group : desc.Groups) {
        std::erase_if(group.Bindings, [&](const auto& entry) {
            const radray::shader::ShaderBindingReference ref{group.GroupSlot, entry.Binding.BindingId};
            return std::ranges::find(iface->ActiveBindings, ref) == iface->ActiveBindings.end();
        });
    }
    std::erase_if(desc.Groups, [](const auto& group) { return group.Bindings.empty(); });
    std::erase_if(desc.PushConstants, [&](const auto& entry) {
        return std::ranges::find(iface->ActivePushConstants, entry.Push.PushId) == iface->ActivePushConstants.end();
    });
    cached = _layouts.Acquire(desc).Release();
    return cached;
}

radray::Nullable<radray::gpu::GraphicsPipelineState*> SrpShaderLibrary::Graphics(const radray::GraphicsPsoKey& key) {
    auto id = key.Shader.Untyped();
    if (auto bucket = _customGraphicsPipelines.find(id); bucket != _customGraphicsPipelines.end()) {
        for (const auto& pipeline : bucket->second)
            if (pipeline.Key == key) return pipeline.State.get();
    }
    if (auto exact = _pipelines.AcquireGraphics(key)) return exact;
    const auto shader = _assets.Get(key.Shader);
    if (!shader || !key.ExplicitLayout) return nullptr;
    const auto iface = shader->GetVariantInterface(key.Variant);
    if (!iface) return nullptr;
    const radray::VertexInput mesh{key.VertexLayouts, key.VertexAttributes, {}};
    auto inputs = iface->VertexInputs;
    bool widened = false;
    for (auto& input : inputs) {
        const auto attribute = std::ranges::find_if(mesh.Attributes, [&](const auto& a) {
            return a.SemanticIndex == input.SemanticIndex && a.Semantic == input.Semantic;
        });
        if (attribute == mesh.Attributes.end()) return nullptr;
        const auto width = VertexComponents(attribute->Format);
        if (width > input.ComponentCount) {
            // RenderPearl may store trailing lanes that the shader never consumes.
            input.ComponentCount = width;
            widened = true;
        }
    }
    radray::ResolvedVertexInputState vertices;
    if (!widened || !radray::ResolveVertexInputState(mesh, inputs, vertices)) return nullptr;
    auto state = _device.CreateGraphicsPipelineState({.PipelineLayout = &key.ExplicitLayout->GetLayout(), .VS = shader->GetStage(key.Variant, radray::gpu::ShaderStage::Vertex), .PS = key.EnablePixelStage ? shader->GetStage(key.Variant, radray::gpu::ShaderStage::Pixel) : std::nullopt, .VertexInput = {vertices.Layouts, vertices.Attributes}, .Primitive = key.Primitive, .DepthStencil = key.DepthStencil, .MultiSample = key.MultiSample, .ColorTargets = key.ColorTargets, .Cache = _nativeCache}).Release();
    if (!state) return nullptr;
    auto* result = state.get();
    _customGraphicsPipelines[id].push_back({key, std::move(state)});
    return result;
}

bool SrpShaderLibrary::IsRegistered(uint64_t handle) const noexcept { return _registered.contains(handle); }

radray::Nullable<radray::gpu::ComputePipelineState*> SrpShaderLibrary::Compute(const radray::ComputePsoKey& key) { return _pipelines.AcquireCompute(key); }
}  // namespace raynium
