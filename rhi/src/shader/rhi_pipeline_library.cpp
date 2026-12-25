#include <luciora/shader/rhi_pipeline_library.h>

#include <algorithm>
#include <bit>

#include <radray/logger.h>
#include <radray/profiler.h>
#include <radray/runtime/frame_slot.h>
#include <radray/runtime/gpu_device.h>

namespace luciora {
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
    return name == "Default" ? std::optional<uint32_t>{0} : std::nullopt;
}

RhiPipelineLibrary::RhiPipelineLibrary(radray::DeviceContext& device)
    : _device(device.GetDevice()),
      _nativeCache(device.GetPipelineCache()) {}

radray::shared_ptr<const RhiPipelineLibrary::CompiledPack> RhiPipelineLibrary::ResolvePack(const radray::shared_ptr<ProgramSource>& source) {
    for (const auto& compiled : _packs)
        if (compiled->Source.lock() == source) return compiled;
    const auto& pack = source->Pack;
    radray::vector<radray::shared_ptr<RhiShaderProgram>> shaders;
    for (const auto& family : pack.Families) {
        // The Vulkan device does not enable nonuniform storage-buffer array indexing.
        if (!family.D3D12 && std::ranges::any_of(family.SharedLayout.Groups, [](const auto& group) {
                return std::ranges::any_of(group.Bindings, [](const auto& entry) {
                    return entry.Binding.Kind == radray::gpu::BindingKind::RawBuffer && entry.Binding.Count > 1;
                });
            })) {
            shaders.emplace_back();
            continue;
        }
        auto shader = RhiShaderProgram::Create(_device, family);
        if (!shader) return {};
        shaders.push_back(std::move(shader));
    }
    auto compiled = radray::make_shared<CompiledPack>();
    compiled->Source = source;
    for (const auto& shader : pack.Shaders) {
        MaterialArchetype material;
        for (const auto& pass : shader.Passes) {
            if (!shaders[pass.Family]) continue;
            material.Passes.push_back({pass.LightMode, pass.KeywordMask, shaders[pass.Family], {}, pack.Families[pass.Family].UsesD3D12DrawBases, pass.PixelLocalFamily >= 0 ? shaders[pass.PixelLocalFamily] : nullptr, {}});
        }
        if (!compiled->Materials.emplace(shader.Id, std::move(material)).second) return {};
    }
    _packs.push_back(compiled);
    for (auto& family : source->Pack.Families)
        for (auto& code : family.Code) decltype(code.Bytes){}.swap(code.Bytes);
    return compiled;
}

bool RhiPipelineLibrary::Publish(std::span<const MaterialChange> changes) {
    for (const auto& change : changes) {
        if (const auto* imported = std::get_if<RegisterPackMaterial>(&change)) {
            auto pack = ResolvePack(imported->Source);
            radray::shared_ptr<const MaterialArchetype> material;
            if (pack) {
                auto found = pack->Materials.find(imported->Shader);
                if (found != pack->Materials.end()) material = {imported->Source, &found->second};
            }
            _registered.emplace(imported->Handle, std::move(material));
        } else {
            _registered.erase(std::get<ReleaseMaterial>(change).Handle);
        }
    }
    return true;
}

void RhiPipelineLibrary::Apply(std::span<const MaterialChange> changes, radray::FrameSlot& slot) {
    if (!Publish(changes)) return;
    std::erase_if(_packs, [&](const auto& pack) {
        if (!pack->Source.expired()) return false;
        for (const auto& [name, material] : pack->Materials)
            for (const auto& pass : material.Passes) {
                for (auto* shader : {pass.Shader.get(), pass.PixelLocalShader.get()}) {
                    if (!shader) continue;
                    Retire(slot, shader);
                }
            }
        slot.Emplace<radray::shared_ptr<const CompiledPack>>(pack);
        return true;
    });
}
void RhiPipelineLibrary::Retire(radray::FrameSlot& slot, const RhiShaderProgram* shader) {
    if (auto it = _customGraphicsPipelines.find(shader); it != _customGraphicsPipelines.end()) {
        for (auto& pipeline : it->second) slot.Emplace<CustomGraphicsPipeline>(std::move(pipeline));
        _customGraphicsPipelines.erase(it);
    }
}

const SrpMaterialPass* MaterialArchetype::Find(std::string_view lightMode, uint64_t mask) const noexcept {
    for (const auto& pass : Passes)
        if (pass.LightMode == lightMode && pass.KeywordMask == mask) return &pass;
    return nullptr;
}

const SrpMaterialPass* RhiPipelineLibrary::Find(uint64_t handle, std::string_view lightMode, uint64_t mask) const noexcept {
    auto record = _registered.find(handle);
    return record == _registered.end() || !record->second ? nullptr : record->second->Find(lightMode, mask);
}

radray::Nullable<radray::shared_ptr<radray::gpu::BindingGroupLayout>> RhiPipelineLayout::GetGroupLayout(uint32_t slot) const {
    auto it = Groups.find(slot);
    if (it == Groups.end()) return nullptr;
    return it->second;
}
radray::Nullable<radray::shared_ptr<RhiPipelineLayout>> RhiPipelineLibrary::Layout(const SrpMaterialPass& pass, uint32_t variant, bool pixelLocal) {
    const auto& shader = pixelLocal ? pass.PixelLocalShader : pass.Shader;
    if (!shader || variant) return nullptr;
    auto& cached = pixelLocal ? pass.PixelLocalLayouts : pass.VariantLayouts;
    if (!cached.empty()) return cached.front();
    auto result = radray::make_shared<RhiPipelineLayout>();
    auto hash = [](size_t value, size_t part) { return value * 16777619u ^ part; };
    size_t key = 0;
    for (auto& group : shader->GetLayoutDesc().Groups) {
        radray::vector<radray::gpu::BindingDescriptor> descriptors;
        for (auto& e : group.Bindings) descriptors.push_back(e.Binding);
        std::ranges::sort(descriptors, {}, &radray::gpu::BindingDescriptor::BindingId);
        size_t code = 0;
        for (auto& d : descriptors) {
            for (auto x : {d.BindingId, uint32_t(d.Kind), d.Count, d.Stages.value()}) code = hash(code, x);
            if (d.D3D12) code = hash(hash(code, d.D3D12->Register), d.D3D12->Space);
            if (d.Vulkan) code = hash(hash(hash(code, d.Vulkan->Set), d.Vulkan->Binding), d.Vulkan->InputAttachmentIndex.value_or(UINT32_MAX));
        }
        auto& bucket = _groups[code];
        std::erase_if(bucket, [](auto& e) { return e.Object.expired(); });
        auto& obj = result->Groups[group.GroupSlot];
        for (auto& e : bucket)
            if (e.Entries == descriptors) {
                obj = e.Object.lock();
                break;
            }
        if (!obj) {
            obj = _device.CreateBindingGroupLayout({descriptors}).Release();
            if (!obj) return nullptr;
            bucket.push_back({std::move(descriptors), obj});
        }
    }
    radray::vector<radray::gpu::PipelineLayoutGroupDescriptor> groups;
    for (auto& [slot, obj] : result->Groups) {
        groups.push_back({slot, obj.get()});
        key = hash(hash(key, slot), reinterpret_cast<size_t>(obj.get()));
    }
    for (auto& e : shader->GetLayoutDesc().PushConstants) {
        result->Pushes.push_back(e.Push);
        key = hash(hash(key, e.Push.Size), e.Push.Stages.value());
    }
    auto& layouts = _layouts[key];
    std::erase_if(layouts, [](auto& e) { return e.expired(); });
    for (auto& ref : layouts)
        if (auto other = ref.lock(); other && other->Groups == result->Groups && other->Pushes == result->Pushes) {
            cached.push_back(other);
            return other;
        }
    result->Layout = _device.CreatePipelineLayout({groups, result->Pushes}).Release();
    if (!result->Layout) return nullptr;
    cached.push_back(result);
    layouts.push_back(result);
    return result;
}
radray::Nullable<radray::gpu::GraphicsPipelineState*> RhiPipelineLibrary::Graphics(const RhiGraphicsKey& original, const radray::gpu::TiledStageTarget* target) {
    namespace gpu = radray::gpu;
    RhiGraphicsKey key = original;
    bool native = false;
    if (target) {
        if (!target->Layout || &target->Layout->GetOwner() != &_device || target->Index >= target->Layout->GetDescription().Stages.size()) return nullptr;
        native = target->Layout->IsNativeTiled();
        const auto& sig = target->Layout->StageSignature(target->Index);
        if (key.ColorTargets.empty())
            for (auto format : sig.Colors) key.ColorTargets.push_back(gpu::ColorTargetState::Default(format));
        if (key.ColorTargets.size() != sig.Colors.size()) return nullptr;
        for (size_t k = 0; k < sig.Colors.size(); ++k) key.ColorTargets[k].Format = sig.Colors[k];
        if (sig.DepthStencil) {
            if (!key.DepthStencil) key.DepthStencil = gpu::DepthStencilState::Default();
            key.DepthStencil->Format = *sig.DepthStencil;
        } else if (key.DepthStencil)
            return nullptr;
        key.MultiSample.Count = sig.Samples;
        if (native && key.PixelLocalVariant) {
            key.Shader = key.PixelLocalVariant->Shader;
            key.Variant = key.PixelLocalVariant->Variant;
            key.ExplicitLayout = key.PixelLocalVariant->ExplicitLayout;
        }
    }
    key.PixelLocalVariant.reset();
    if (!key.Shader || !key.ExplicitLayout || key.Variant) return nullptr;
    auto& bucket = _customGraphicsPipelines[key.Shader];
    for (auto& p : bucket)
        if (p.Key == key && bool(p.Target) == native && (!native || *p.Target == *target)) return p.State.get();
    radray::vector<gpu::VertexAttribute> attrs;
    for (auto& input : key.Shader->GetFamilyDesc().Interface.VertexInputs) {
        auto it = std::ranges::find_if(key.VertexAttributes, [&](const auto& a) { return a.Semantic == input.Semantic && a.SemanticIndex == input.SemanticIndex; });
        if (it == key.VertexAttributes.end() || VertexComponents(it->Format) < input.ComponentCount) return nullptr;
        attrs.push_back({it->BufferBinding, it->Offset, it->Semantic, it->SemanticIndex, it->Format, input.Location});
    }
    gpu::GraphicsPipelineStateDescriptor desc{.PipelineLayout = key.ExplicitLayout->Layout.get(), .VS = key.Shader->GetStage(0, gpu::ShaderStage::Vertex), .PS = key.EnablePixelStage ? key.Shader->GetStage(0, gpu::ShaderStage::Pixel) : std::nullopt, .VertexInput = {key.VertexLayouts, attrs}, .Primitive = key.Primitive, .DepthStencil = key.DepthStencil, .MultiSample = key.MultiSample, .ColorTargets = key.ColorTargets, .Cache = _nativeCache};
    auto obj = (native ? target->Layout->CreatePipeline(desc, target->Index) : _device.CreateGraphicsPipelineState(desc)).Release();
    if (!obj) return nullptr;
    bucket.push_back({std::move(key), native ? std::optional{*target} : std::nullopt, std::move(obj)});
    return bucket.back().State.get();
}
bool RhiPipelineLibrary::IsRegistered(uint64_t handle) const noexcept { return _registered.contains(handle); }
}  // namespace luciora
