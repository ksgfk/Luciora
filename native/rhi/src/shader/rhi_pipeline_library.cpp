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

// SHA-256 over the serialized container, including metadata and both backends.
radray::array<uint32_t, 8> PackDigest(std::span<const radray::byte> bytes) noexcept {
    constexpr uint32_t kRoundConstants[]{
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    radray::array<uint32_t, 8> hash{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    const auto compress = [&](const radray::byte* block) {
        uint32_t w[64]{};
        for (unsigned i = 0; i < 64; ++i)
            w[i / 4] |= std::to_integer<uint32_t>(block[i]) << (24 - 8 * (i % 4));
        for (unsigned i = 16; i < 64; ++i) {
            const auto x = w[i - 15], y = w[i - 2];
            w[i] = w[i - 16] + (std::rotr(x, 7) ^ std::rotr(x, 18) ^ (x >> 3)) + w[i - 7] + (std::rotr(y, 17) ^ std::rotr(y, 19) ^ (y >> 10));
        }
        auto [a, b, c, d, e, f, g, h] = hash;
        for (unsigned i = 0; i < 64; ++i) {
            const auto t = h + (std::rotr(e, 6) ^ std::rotr(e, 11) ^ std::rotr(e, 25)) + ((e & f) ^ (~e & g)) + kRoundConstants[i] + w[i];
            const auto u = (std::rotr(a, 2) ^ std::rotr(a, 13) ^ std::rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            h = g;
            g = f;
            f = e;
            e = d + t;
            d = c;
            c = b;
            b = a;
            a = t + u;
        }
        const radray::array state{a, b, c, d, e, f, g, h};
        for (unsigned i = 0; i < 8; ++i) hash[i] += state[i];
    };
    const uint64_t bits = bytes.size() * 8;
    while (bytes.size() >= 64) {
        compress(bytes.data());
        bytes = bytes.subspan(64);
    }
    radray::array<radray::byte, 128> tail{};
    std::copy(bytes.begin(), bytes.end(), tail.begin());
    tail[bytes.size()] = radray::byte{0x80};
    const size_t size = bytes.size() < 56 ? 64 : 128;
    for (unsigned i = 0; i < 8; ++i) tail[size - 1 - i] = radray::byte((bits >> (8 * i)) & 255);
    compress(tail.data());
    if (size > 64) compress(tail.data() + 64);
    return hash;
}

uint32_t RhiPipelineLibrary::IndirectDrawLimit() const noexcept {
    const auto& caps = _device.GetCapabilities();
    return caps.Features.IndirectDrawCount && caps.Features.IndirectFirstInstance ? caps.Limits.MaxDrawIndirectCount : 0;
}

RhiPipelineLibrary::RhiPipelineLibrary(radray::DeviceContext& device)
    : _device(device.GetDevice()),
      _nativeCache(device.GetPipelineCache()) {}

RhiPipelineLibrary::RhiPipelineLibrary(const RhiPipelineLibrary& session, WorldTag)
    : _device(session._device), _nativeCache(session._nativeCache), _world(true),
      _defaults(session._defaults), _materials(session._materials) {}

radray::unique_ptr<RhiPipelineLibrary> RhiPipelineLibrary::CreateWorldLibrary() const {
    return radray::unique_ptr<RhiPipelineLibrary>(new RhiPipelineLibrary(*this, WorldTag{}));
}

void RhiPipelineLibrary::ActivateWorldLibrary(RhiPipelineLibrary& world) noexcept {
    _activeWorld = &world;
    ++_worldRevision;
}

RhiPipelineLibrary& RhiPipelineLibrary::WorldLibrary() noexcept {
    return _activeWorld ? *_activeWorld : *this;
}

uint64_t RhiPipelineLibrary::WorldRevision() const noexcept {
    return _worldRevision;
}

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
            auto state = SrpPassStateTemplate::Parse(pass.RenderState, pack.Families[pass.Family]);
            if (!state) return {};
            material.Passes.push_back({pass.LightMode, pass.KeywordMask, std::move(*state), shaders[pass.Family], {}, pack.Families[pass.Family].UsesD3D12DrawBases, pass.PixelLocalFamily >= 0 ? shaders[pass.PixelLocalFamily] : nullptr, {}});
        }
        if (!compiled->Materials.emplace(shader.Id, std::move(material)).second) return {};
    }
    _packs.push_back(compiled);
    for (auto& family : source->Pack.Families)
        for (auto& code : family.Code) decltype(code.Bytes){}.swap(code.Bytes);
    return compiled;
}

bool RhiPipelineLibrary::LoadDefaults(const radray::shared_ptr<ProgramSource>& source) {
    _defaults = ResolvePack(source);
    _defaultSource = source;
    return bool(_defaults);
}

const MaterialArchetype* RhiPipelineLibrary::Builtin(std::string_view shader) const noexcept {
    if (_world) {
        auto current = _materials.find(shader);
        if (current != _materials.end()) return current->second.get();
    }
    if (!_defaults) return nullptr;
    const auto found = _defaults->Materials.find(shader);
    return found == _defaults->Materials.end() ? nullptr : &found->second;
}

const RhiPipelineLibrary::FullscreenPass* RhiPipelineLibrary::Fullscreen(
    const SrpMaterialPass& pass, uint32_t variant, radray::gpu::TextureFormat format, radray::gpu::TextureFormat second) {
    const auto id = std::tuple{pass.Shader.get(), variant, format, second, pass.LightMode, pass.KeywordMask};
    if (auto it = _fullscreen.find(id); it != _fullscreen.end()) {
#ifdef RADRAY_ENABLE_PROFILER
        static uint64_t hits = 0;
        RADRAY_PROFILE_PLOT("Luciora.Shader.FullscreenCacheHits", double(++hits));
#endif
        return &it->second;
    }
#ifdef RADRAY_ENABLE_PROFILER
    static uint64_t misses = 0;
    RADRAY_PROFILE_PLOT("Luciora.Shader.FullscreenCacheMisses", double(++misses));
#endif
    const auto& asset = *pass.Shader;
    const auto iface = asset.GetVariantInterface(variant);
    if (!iface || iface->Stages != radray::gpu::ShaderStage::Graphics || !iface->VertexInputs.empty() ||
        !iface->ActivePushConstants.empty()) return nullptr;
    FullscreenPass result;
    result.UniformAlignment = std::max<uint64_t>(1, _device.GetCapabilities().Limits.CBufferOffsetAlignment);
    result.Layout = Layout(pass, variant).Release();
    if (!result.Layout) return nullptr;
    RhiGraphicsKey key{};
    key.Shader = pass.Shader.get();
    key.Variant = variant;
    key.ExplicitLayout = result.Layout;
    key.Primitive.Cull = radray::gpu::CullMode::None;
    key.ColorTargets.push_back(radray::gpu::ColorTargetState::Default(format));
    if (second != radray::gpu::TextureFormat::UNKNOWN) key.ColorTargets.push_back(radray::gpu::ColorTargetState::Default(second));
    if (!pass.State.Apply(key.Primitive, key.DepthStencil, key.ColorTargets)) return nullptr;
    result.Pipeline = Graphics(key).Get();
    if (!result.Pipeline) return nullptr;
    const auto& shared = asset.GetFamilyDesc().SharedLayout;
    for (const auto& group : shared.Groups) {
        for (const auto& binding : group.Bindings) {
            const auto loc = asset.FindBinding(binding.Name);
            if (!loc || std::ranges::find(iface->ActiveBindings, loc->Reference) == iface->ActiveBindings.end()) continue;
            result.Bindings.emplace(binding.Name, *loc);
            if (binding.Name == "SceneColor") result.SceneColor = loc->Reference;
            if (binding.Name == "OutputParameters") {
                result.OutputParameters = loc->Reference;
                result.OutputBytes = loc->BufferByteSize;
                result.OutputSizes = loc->BufferByteSize >= 32;
            }
        }
    }
    if (result.Bindings.size() != iface->ActiveBindings.size()) return nullptr;
    if (result.OutputBytes && result.Bindings.contains("SceneColor") && result.SceneColor.GroupSlot == result.OutputParameters.GroupSlot)
        result.OutputGroup = result.Layout->GetGroupLayout(result.SceneColor.GroupSlot).Release();
    return &_fullscreen.emplace(id, std::move(result)).first->second;
}

bool RhiPipelineLibrary::Replace(std::span<const radray::shared_ptr<ProgramSource>> packs) {
    decltype(_materials) next;
    for (const auto& source : packs) {
        auto pack = ResolvePack(source);
        if (!pack) return false;
        for (const auto& [id, material] : pack->Materials) {
            radray::shared_ptr<const MaterialArchetype> ref(source, &material);
            if (!next.emplace(id, std::move(ref)).second) return false;
        }
    }
    _materials.swap(next);
    return true;
}

bool RhiPipelineLibrary::Publish(std::span<const MaterialChange> changes, const std::function<bool()>& rebuildWorld) {
    for (const auto& change : changes) {
        if (const auto* mount = std::get_if<MountShaderPacks>(&change)) {
            auto previous = std::move(_materials);
            if (Replace(mount->Packs) && (!rebuildWorld || rebuildWorld())) {
                _generation = mount->Generation;
            } else {
                _materials = std::move(previous);
                RADRAY_ERR_LOG("Could not materialize reloaded shader packs; retaining previous shader library");
                return false;
            }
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
                if (found != pack->Materials.end()) material = {imported->Source, &found->second};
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
                    if (_activeWorld) _activeWorld->Retire(slot, shader);
                }
            }
        slot.Emplace<radray::shared_ptr<const CompiledPack>>(pack);
        return true;
    });
}
void RhiPipelineLibrary::Retire(radray::FrameSlot& slot, const RhiShaderProgram* shader) {
    std::erase_if(_fullscreen, [&](const auto& item) { return std::get<0>(item.first) == shader; });
    if (auto it = _customGraphicsPipelines.find(shader); it != _customGraphicsPipelines.end()) {
        for (auto& pipeline : it->second) slot.Emplace<CustomGraphicsPipeline>(std::move(pipeline));
        _customGraphicsPipelines.erase(it);
    }
    std::erase_if(_compute, [&](ComputeObject& item) {
        if (item.Key.Shader != shader) return false;
        slot.Emplace<ComputeObject>(std::move(item));
        return true;
    });
}

const SrpMaterialPass* MaterialArchetype::Find(std::string_view lightMode, uint64_t mask) const noexcept {
    for (const auto& pass : Passes)
        if (pass.LightMode == lightMode && pass.KeywordMask == mask) return &pass;
    return nullptr;
}

const SrpMaterialPass* RhiPipelineLibrary::Find(std::string_view shader, std::string_view lightMode, uint64_t mask) const noexcept {
    auto record = _materials.find(shader);
    return record == _materials.end() ? nullptr : record->second->Find(lightMode, mask);
}

const MaterialArchetype* RhiPipelineLibrary::Material(uint64_t handle) const noexcept {
    auto record = _registered.find(handle);
    return record == _registered.end() ? nullptr : record->second.get();
}

const SrpMaterialPass* RhiPipelineLibrary::Find(uint64_t handle, std::string_view lightMode, uint64_t mask) const noexcept {
    const auto* material = Material(handle);
    return material ? material->Find(lightMode, mask) : nullptr;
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
radray::Nullable<radray::gpu::ComputePipelineState*> RhiPipelineLibrary::Compute(const RhiComputeKey& key) {
    if (!key.Shader || !key.ExplicitLayout) return nullptr;
    for (auto& entry : _compute)
        if (entry.Key == key) return entry.State.get();
    auto cs = key.Shader->GetStage(key.Variant, radray::gpu::ShaderStage::Compute);
    if (!cs) return nullptr;
    auto pso = _device.CreateComputePipelineState({key.ExplicitLayout->Layout.get(), *cs, _nativeCache}).Release();
    if (!pso) return nullptr;
    _compute.push_back({key, std::move(pso)});
    return _compute.back().State.get();
}
}  // namespace luciora
