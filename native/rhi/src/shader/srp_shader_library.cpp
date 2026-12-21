#include <luciora/shader/srp_shader_library.h>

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
    const auto& variants = Shader.Get()->GetFamilyDesc().Variants;
    for (uint32_t i = 0; i < variants.size(); ++i)
        if (variants[i].Name == name) return i;
    return std::nullopt;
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

SrpShaderLibrary::SrpShaderLibrary(radray::DeviceContext& device)
    : _device(device.GetDevice()),
      // D3D12 starts with an empty driver library. The runtime PSO cache already retains every state created here.
      _nativeCache(_device.GetBackend() == radray::gpu::GpuBackend::D3D12 ? nullptr : device.GetPipelineCache()),
      _assets(radray::make_shared<radray::AssetManager>()),
      _layouts(_device), _pipelines(_device, *_assets, _layouts, _nativeCache) {}

SrpShaderLibrary::SrpShaderLibrary(const SrpShaderLibrary& session, WorldTag)
    : _device(session._device), _nativeCache(session._nativeCache), _world(true),
      _assets(session._assets), _layouts(_device), _pipelines(_device, *_assets, _layouts, _nativeCache),
      _defaults(session._defaults), _materials(session._materials) {}

radray::unique_ptr<SrpShaderLibrary> SrpShaderLibrary::CreateWorldLibrary() const {
    return radray::unique_ptr<SrpShaderLibrary>(new SrpShaderLibrary(*this, WorldTag{}));
}

void SrpShaderLibrary::ActivateWorldLibrary(SrpShaderLibrary& world) noexcept {
    _activeWorld = &world;
    ++_worldRevision;
}

SrpShaderLibrary& SrpShaderLibrary::WorldLibrary() noexcept {
    return _activeWorld ? *_activeWorld : *this;
}

uint64_t SrpShaderLibrary::WorldRevision() const noexcept {
    return _worldRevision;
}

radray::shared_ptr<const SrpShaderLibrary::CompiledPack> SrpShaderLibrary::ResolvePack(const radray::shared_ptr<SrpPackSource>& source) {
    for (const auto& compiled : _packs)
        if (compiled->Source.lock() == source) return compiled;
    if (source->Pack.Bytecode.empty()) return {};

    const auto& pack = source->Pack;
    constexpr radray::array kStages{radray::gpu::ShaderStage::Vertex, radray::gpu::ShaderStage::Pixel, radray::gpu::ShaderStage::Compute};
    const auto backend = _device.GetBackend();
    const auto target = backend == radray::gpu::GpuBackend::Vulkan ? radray::shader::ShaderTarget::SPIRV : radray::shader::ShaderTarget::DXIL;
    radray::vector<radray::ShaderAssetDesc> families(pack.Families.size());
    for (size_t i = 0; i < families.size(); ++i) families[i].Family = pack.Families[i];
    for (const auto& binding : pack.Stages) {
        const auto& code = pack.Bytecode[binding.Bytecode];
        if (code.Target == target)
            families[binding.Family].Stages.push_back({binding.Variant, backend, kStages[uint32_t(binding.Stage)], binding.Entry, code.Bytes});
    }
    radray::vector<radray::AssetRef<radray::ShaderAsset>> shaders;
    for (const auto& family : families) {
        if (family.Stages.empty()) {
            shaders.emplace_back();
            continue;
        }
        auto asset = radray::ShaderAsset::Create(_device, family);
        if (!asset) return {};
        shaders.push_back(_assets->Emplace(std::move(*asset)));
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
        const auto bases = shader.Tags.find("luciora:draw_bases");
        const bool usesDrawBases = bases != shader.Tags.end() && bases->second == "d3d12";
        for (const auto& pass : shader.Passes) {
            auto state = SrpPassStateTemplate::Parse(pass.RenderState, pack.Families[pass.Family]);
            if (!state) return {};
            material.Passes.push_back({pass.LightMode, pass.KeywordMask, std::move(*state), shaders[pass.Family], {}, usesDrawBases, pass.PixelLocalFamily >= 0 ? shaders[pass.PixelLocalFamily] : radray::AssetRef<radray::ShaderAsset>{}, {}});
        }
        if (!compiled->Materials.emplace(shader.Id, std::move(material)).second) return {};
    }
    _packs.push_back(compiled);
    decltype(source->Pack.Bytecode){}.swap(source->Pack.Bytecode);
    return compiled;
}

bool SrpShaderLibrary::LoadDefaults(const radray::shared_ptr<SrpPackSource>& source) {
    _defaults = ResolvePack(source);
    _defaultSource = source;
    return bool(_defaults);
}

const MaterialArchetype* SrpShaderLibrary::Builtin(std::string_view shader) const noexcept {
    if (_world) {
        auto current = _materials.find(shader);
        if (current != _materials.end()) return current->second.get();
    }
    if (!_defaults) return nullptr;
    const auto found = _defaults->Materials.find(shader);
    return found == _defaults->Materials.end() ? nullptr : &found->second;
}

bool SrpShaderLibrary::HasOutputSizes(const radray::shader::ShaderFamilyLayoutDesc& family, uint32_t type) {
    const auto field = radray::shader::FindShaderTypeMember(family.SharedLayout.Types, type, "OutputSizes");
    return field && field->AbsoluteOffset == 16 && field->Size == 16 && field->RowCount == 1 &&
           field->ColumnCount == 4 && field->ElementCount == 1 && field->Kind == radray::shader::ShaderTypeKind::Vector &&
           field->ScalarKind == radray::shader::ShaderScalarKind::SignedInteger;
}

const SrpShaderLibrary::FullscreenPass* SrpShaderLibrary::Fullscreen(
    const SrpMaterialPass& pass, uint32_t variant, radray::gpu::TextureFormat format, radray::gpu::TextureFormat second) {
    const auto id = std::tuple{pass.Shader.GetHandle().Untyped(), variant, format, second, pass.LightMode, pass.KeywordMask};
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
    const auto& asset = *pass.Shader.Get();
    const auto iface = asset.GetVariantInterface(variant);
    if (!iface || iface->Stages != radray::gpu::ShaderStage::Graphics || !iface->VertexInputs.empty() ||
        !iface->ActivePushConstants.empty()) return nullptr;
    FullscreenPass result;
    result.UniformAlignment = std::max<uint64_t>(1, _device.GetCapabilities().Limits.CBufferOffsetAlignment);
    result.Layout = Layout(pass, variant).Release();
    if (!result.Layout) return nullptr;
    radray::GraphicsPsoKey key{};
    key.Shader = pass.Shader.GetHandle();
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
                result.OutputSizes = loc->TypeIndex && loc->BufferByteSize >= 32 && HasOutputSizes(asset.GetFamilyDesc(), *loc->TypeIndex);
            }
        }
    }
    if (result.Bindings.size() != iface->ActiveBindings.size()) return nullptr;
    if (result.OutputBytes && result.Bindings.contains("SceneColor") && result.SceneColor.GroupSlot == result.OutputParameters.GroupSlot)
        result.OutputGroup = result.Layout->GetGroupLayout(result.SceneColor.GroupSlot).Release();
    return &_fullscreen.emplace(id, std::move(result)).first->second;
}

bool SrpShaderLibrary::Replace(std::span<const radray::shared_ptr<SrpPackSource>> packs) {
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

bool SrpShaderLibrary::Publish(std::span<const MaterialChange> changes, const std::function<bool()>& rebuildWorld) {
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

void SrpShaderLibrary::Apply(std::span<const MaterialChange> changes, radray::FrameSlot& slot) {
    if (!Publish(changes)) return;
    std::erase_if(_packs, [](const auto& pack) { return pack->Source.expired(); });
    if (_assets->HasPendingGarbage()) {
        auto* retired = slot.Emplace<radray::AssetGarbageBatch>();
        _assets->CollectGarbage(*retired);
        RetireInvalidated(slot);
        if (_activeWorld) _activeWorld->RetireInvalidated(slot);
    }
}

void SrpShaderLibrary::RetireInvalidated(radray::FrameSlot& slot) {
    std::erase_if(_fullscreen, [&](const auto& item) { return !_assets->GetRevision(std::get<0>(item.first)); });
    _pipelines.RetireInvalidated(slot);
    for (auto it = _customGraphicsPipelines.begin(); it != _customGraphicsPipelines.end();) {
        if (_assets->GetRevision(it->first)) {
            ++it;
            continue;
        }
        for (auto& pso : it->second) slot.Emplace<CustomGraphicsPipeline>(std::move(pso));
        it = _customGraphicsPipelines.erase(it);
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

radray::Nullable<radray::shared_ptr<radray::GpuPipelineLayout>> SrpShaderLibrary::Layout(const SrpMaterialPass& pass, uint32_t variant, bool pixelLocal) {
    const auto& shader = *(pixelLocal ? pass.PixelLocalShader : pass.Shader).Get();
    auto& layouts = pixelLocal ? pass.PixelLocalLayouts : pass.VariantLayouts;
    const auto iface = shader.GetVariantInterface(variant);
    if (!iface) return nullptr;
    if (layouts.empty()) layouts.resize(shader.GetFamilyDesc().Variants.size());
    auto& cached = layouts[variant];
    if (cached) {
#ifdef RADRAY_ENABLE_PROFILER
        static uint64_t hits = 0;
        RADRAY_PROFILE_PLOT("Luciora.Shader.VariantLayoutCacheHits", double(++hits));
#endif
        return cached;
    }
#ifdef RADRAY_ENABLE_PROFILER
    static uint64_t misses = 0;
    RADRAY_PROFILE_PLOT("Luciora.Shader.VariantLayoutCacheMisses", double(++misses));
#endif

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

radray::Nullable<radray::gpu::GraphicsPipelineState*> SrpShaderLibrary::Graphics(const radray::GraphicsPsoKey& key, const radray::gpu::TiledStageTarget* target) {
    const bool native = target && target->Layout->IsNativeTiled();
    const auto* local = native && key.PixelLocalVariant ? &*key.PixelLocalVariant : nullptr;
    const auto handle = local ? local->Shader : key.Shader;
    auto id = handle.Untyped();
    if (auto bucket = _customGraphicsPipelines.find(id); bucket != _customGraphicsPipelines.end()) {
        for (const auto& pipeline : bucket->second)
            if (pipeline.Key == key && bool(pipeline.Target) == native && (!native || *pipeline.Target == *target)) {
#ifdef RADRAY_ENABLE_PROFILER
                static uint64_t customHits = 0;
                RADRAY_PROFILE_PLOT("Luciora.Shader.CustomGraphicsCacheHits", double(++customHits));
#endif
                return pipeline.State.get();
            }
    }
    if (auto exact = target ? _pipelines.AcquireGraphics(key, *target) : _pipelines.AcquireGraphics(key)) {
#ifdef RADRAY_ENABLE_PROFILER
        static uint64_t psoSuccesses = 0;
        RADRAY_PROFILE_PLOT("Luciora.Shader.GraphicsPsoAcquireSuccess", double(++psoSuccesses));
#endif
        return exact;
    }
#ifdef RADRAY_ENABLE_PROFILER
    static uint64_t psoFailures = 0;
    RADRAY_PROFILE_PLOT("Luciora.Shader.GraphicsPsoAcquireFailure", double(++psoFailures));
#endif
    const auto shader = _assets->Get(handle);
    const auto& layout = local ? local->ExplicitLayout : key.ExplicitLayout;
    const auto variant = local ? local->Variant : key.Variant;
    if (!shader || !layout) return nullptr;
    const auto iface = shader->GetVariantInterface(variant);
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
    radray::gpu::GraphicsPipelineStateDescriptor desc{.PipelineLayout = &layout->GetLayout(), .VS = shader->GetStage(variant, radray::gpu::ShaderStage::Vertex), .PS = key.EnablePixelStage ? shader->GetStage(variant, radray::gpu::ShaderStage::Pixel) : std::nullopt, .VertexInput = {vertices.Layouts, vertices.Attributes}, .Primitive = key.Primitive, .DepthStencil = key.DepthStencil, .MultiSample = key.MultiSample, .ColorTargets = key.ColorTargets, .Cache = _nativeCache};
    auto state = (native ? target->Layout->CreatePipeline(desc, target->Index) : _device.CreateGraphicsPipelineState(desc)).Release();
    if (!state) return nullptr;
    auto* result = state.get();
    _customGraphicsPipelines[id].push_back({key, native ? std::optional{*target} : std::nullopt, std::move(state)});
#ifdef RADRAY_ENABLE_PROFILER
    static uint64_t customCreates = 0;
    RADRAY_PROFILE_PLOT("Luciora.Shader.CustomGraphicsCreated", double(++customCreates));
#endif
    return result;
}

bool SrpShaderLibrary::IsRegistered(uint64_t handle) const noexcept { return _registered.contains(handle); }

radray::Nullable<radray::gpu::ComputePipelineState*> SrpShaderLibrary::Compute(const radray::ComputePsoKey& key) {
    auto pipeline = _pipelines.AcquireCompute(key);
#ifdef RADRAY_ENABLE_PROFILER
    static uint64_t hits = 0;
    static uint64_t misses = 0;
    if (pipeline) {
        RADRAY_PROFILE_PLOT("Luciora.Shader.ComputePsoAcquireSuccess", double(++hits));
    } else {
        RADRAY_PROFILE_PLOT("Luciora.Shader.ComputePsoAcquireFailure", double(++misses));
    }
#endif
    return pipeline;
}
}  // namespace luciora
