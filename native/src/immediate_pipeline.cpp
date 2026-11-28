#include <raynium/immediate_pipeline.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <optional>
#include <utility>

#include <radray/logger.h>
#include <raynium/legacy_shader_programs.h>

namespace raynium {
bool ImmediatePipeline::UsesTerrainDrawIds() const noexcept {
    const radray::gpu::VertexBufferLayout logical{1, 32, radray::gpu::VertexStepMode::Instance};
    return _mode == "raynium:vanilla_compat" && _mask == 1 && std::ranges::find(State.Vertices, logical) != State.Vertices.end();
}

bool ImmediatePipeline::SupportsResidentTerrain() const noexcept {
    using Step = radray::gpu::VertexStepMode;
    const radray::gpu::VertexBufferLayout mesh{0, 28, Step::Vertex}, instances{1, 16, Step::Instance};
    return _mode == "raynium:vanilla_compat" && _mask == 1 && State.Primitive.Topology == radray::gpu::PrimitiveTopology::TriangleList &&
           State.Vertices.size() == 2 && std::ranges::find(State.Vertices, mesh) != State.Vertices.end() &&
           (UsesTerrainDrawIds() || std::ranges::find(State.Vertices, instances) != State.Vertices.end());
}

bool ImmediatePipeline::ResolveProgram() {
    if (Program) return true;
    const auto* pass = _library->Find(_material, _mode, _mask);
    if (!pass) return false;
    auto variant = pass->FindVariant(_variant);
    if (!variant) return false;
    const auto* asset = pass->Shader.Get().Get();
    auto iface = asset->GetVariantInterface(*variant);
    if (!iface || iface->Stages != radray::gpu::ShaderStage::Graphics || iface->ActivePushConstants.size() > 1) return false;
    auto layout = _library->Layout(*pass, *variant).Release();
    if (!layout) return false;
    auto program = radray::make_unique<RasterProgram>();
    program->ReflectedGroups = true;
    if (_mode != "raynium:immediate" && _mode != "raynium:vanilla_compat") {
        const auto view = asset->FindBinding("PerView");
        if (view && view->Reference.GroupSlot == 0 && view->Kind == radray::gpu::BindingKind::CBuffer && view->Count == 1 &&
            view->BufferByteSize <= sizeof(rn_world_state) && std::ranges::find(iface->ActiveBindings, view->Reference) != iface->ActiveBindings.end())
            program->PerViewSlot = view->Reference.BindingId;
    }
    auto drawBases = asset->FindBinding("RnDrawBases");
    if (_mode == "raynium:vanilla_compat" && _mask == 1) {
        const auto frame = asset->FindBinding("RnTerrainFrame");
        if (frame && std::ranges::find(iface->ActiveBindings, frame->Reference) != iface->ActiveBindings.end()) {
            if (frame->Kind != radray::gpu::BindingKind::CBuffer || frame->BufferByteSize != 224 || frame->Count != 1) return false;
            program->ResidentFrame = frame->Reference;
        }
        const auto quads = asset->FindBinding("RnOriginalQuads");
        if (quads && std::ranges::find(iface->ActiveBindings, quads->Reference) != iface->ActiveBindings.end()) {
            if (!UsesTerrainDrawIds() || quads->Kind != radray::gpu::BindingKind::TypedBuffer || quads->Count != 1) return false;
            program->OriginalQuads = quads->Reference;
        }
    }
    if (!iface->ActivePushConstants.empty()) {
        program->PushId = iface->ActivePushConstants.front();
        const auto& constants = asset->GetLayoutDesc().PushConstants;
        auto block = std::ranges::find_if(constants, [&](const auto& entry) { return entry.Push.PushId == program->PushId; });
        if (block == constants.end()) return false;
        program->PushBytes = block->Push.Size;
    }
    for (auto ref : iface->ActiveBindings) {
        if (ref.GroupSlot >= program->Groups.size()) return false;
        if (pass->UsesD3D12DrawBases && drawBases && drawBases->Reference == ref && ref.GroupSlot == 3 &&
            asset->GetBackend() == radray::gpu::GpuBackend::D3D12) {
            if (drawBases->Kind != radray::gpu::BindingKind::CBuffer || drawBases->BufferByteSize > 16 ||
                std::ranges::count(iface->ActiveBindings, ref.GroupSlot, &radray::shader::ShaderBindingReference::GroupSlot) != 1) return false;
            program->DrawBasesGroup = ref.GroupSlot;
            program->DrawBasesSlot = ref.BindingId;
            program->DrawBasesLayout = layout->GetGroupLayout(ref.GroupSlot).Release();
            if (!program->DrawBasesLayout) return false;
            continue;
        }
        if (!program->Groups[ref.GroupSlot]) {
            program->Groups[ref.GroupSlot] = layout->GetGroupLayout(ref.GroupSlot).Release();
            if (!program->Groups[ref.GroupSlot]) return false;
        }
        program->Required[ref.GroupSlot].push_back(ref.BindingId);
        if (ref.BindingId < 64) program->RequiredMask[ref.GroupSlot] |= uint64_t{1} << ref.BindingId;
        else program->HasHighBindings = true;
    }
    _materialKey.Shader = pass->Shader.GetHandle();
    _materialKey.Variant = *variant;
    _materialKey.ExplicitLayout = std::move(layout);
    _materialKey.Primitive = State.Primitive;
    _materialKey.ColorTargets = State.Colors;
    _materialKey.VertexLayouts = State.Vertices;
    _materialProgram = std::move(program);
    Program = _materialProgram.get();
    return true;
}

ImmediatePipeline* ImmediatePipeline::SelectWorldMode(std::string_view mode, WorldDrawOrigin origin) {
    if (mode.empty()) {
        if (origin != WorldDrawOrigin::Native && _mode == "raynium:immediate" && _library &&
            _library->Find(_material, "raynium:vanilla_compat", _mask)) mode = "raynium:vanilla_compat";
        else return this;
    }
    if (origin == WorldDrawOrigin::Custom && mode != "raynium:vanilla_compat") return nullptr;
    if (mode == _mode || (mode == "raynium:vanilla_compat" && origin != WorldDrawOrigin::Native &&
                          (!_library || !_library->Find(_material, mode, _mask)))) return this;
    if (!_library) return nullptr;
    const auto found = _worldPrograms.find(mode);
    if (found != _worldPrograms.end()) return found->second.get();
    const auto* pass = _library->Find(_material, mode, _mask);
    if (!pass) return nullptr;
    std::string_view variant = _variant;
    if (!pass->FindVariant(variant)) {
        if (!pass->FindVariant("Default")) return nullptr;
        variant = "Default";
    }
    auto child = radray::make_unique<ImmediatePipeline>();
    child->State = State;
    child->_materialKey.VertexAttributes = _materialKey.VertexAttributes;
    child->_library = _library;
    child->_material = _material;
    child->_mask = _mask;
    child->_mode.assign(mode);
    child->_variant.assign(variant);
    auto* result = child.get();
    _worldPrograms.emplace(radray::string(mode), std::move(child));
    return result;
}

bool ImmediatePipeline::Accepts(const RasterPassTargets& targets) const noexcept {
    if (targets.Formats.size() != State.Colors.size()) return false;
    for (size_t i = 0; i < targets.Formats.size(); ++i) {
        const auto format = targets.Formats[i];
        const auto original = State.Colors[i].Format;
        if (original != format && (!targets.World || !_library || original == radray::gpu::TextureFormat::UNKNOWN ||
                                   format == radray::gpu::TextureFormat::UNKNOWN)) return false;
    }
    return true;
}

radray::gpu::GraphicsPipelineState* ImmediatePipeline::Resolve(
    radray::gpu::Device& device,
    radray::gpu::TextureFormat depthFormat, const RasterPassTargets& targets) {
    std::optional<radray::gpu::DepthStencilState> depth;
    if (depthFormat != radray::gpu::TextureFormat::UNKNOWN) {
        depth = State.Depth.value_or(radray::gpu::DepthStencilState{.DepthCompare = radray::gpu::CompareFunction::Always});
        depth->Format = depthFormat;
    } else if (State.Depth) {
        return nullptr;
    }
    if (_library) {
        for (size_t i = 0; i < State.Colors.size(); ++i)
            _materialKey.ColorTargets[i].Format = targets.Formats[i];
        _materialKey.DepthStencil = depth;
        auto* state = _library->Graphics(_materialKey).Get();
        if (!state) RADRAY_ERR_LOG("Cannot create material {} graphics pipeline for {} variant {}", _material, _mode, _variant);
        return state;
    }
    return ResolveLegacy(device, depthFormat, depth);
}

radray::unique_ptr<ImmediatePipeline> ImmediatePipeline::Create(
    radray::gpu::Device& device,
    LegacyShaderPrograms* legacy,
    const rn_pipeline_desc& desc,
    SrpShaderLibrary& library,
    radray::Nullable<radray::gpu::PipelineCache*> cache) {
    const bool material = desc.struct_size == sizeof(rn_material_pipeline_desc);
    if ((!material && desc.struct_size != sizeof(desc)) || !desc.program || !desc.words || desc.word_count < 9) return {};
    const auto* w = desc.words;
    const uint32_t topology = w[0];
    const uint32_t flags = w[1];
    const uint32_t compare = w[2];
    const uint32_t bindings = w[6];
    const uint32_t attributes = w[7];
    const uint32_t colors = w[8];
    if (topology > 3 || flags > 3 || compare > 8 || w[3] > 1 ||
        bindings > device.GetCapabilities().Limits.MaxVertexInputBindings ||
        attributes > 32 || colors > device.GetCapabilities().Limits.MaxColorAttachments ||
        desc.word_count != 9ull + 3ull * bindings + 4ull * attributes + 9ull * colors) {
        return {};
    }
    const auto bias = std::bit_cast<float>(w[4]);
    const auto slope = std::bit_cast<float>(w[5]);
    if (!std::isfinite(bias) || double(bias) < INT32_MIN || double(bias) > INT32_MAX || !std::isfinite(slope)) return {};
    auto item = radray::make_unique<ImmediatePipeline>();
    if (desc.shader_pack_size > kShaderPackMaxSize || (desc.shader_pack_size && !desc.shader_pack)) return {};
    if (material) {
        const auto& srp = reinterpret_cast<const rn_material_pipeline_desc&>(desc);
        if (!srp.material || !srp.light_mode || !*srp.light_mode || !srp.variant || !*srp.variant || desc.shader_pack_size) return {};
        item->_library = &library;
        item->_material = srp.material;
        item->_mode = srp.light_mode;
        item->_variant = srp.variant;
        item->_mask = srp.keyword_mask;
    } else {
        if (!legacy) return {};
        const std::span bytes{static_cast<const radray::byte*>(desc.shader_pack), size_t(desc.shader_pack_size)};
        item->Program = legacy->GetProgram(device, desc.program, bytes);
        if (!item->Program) return {};
    }
    item->_cache = cache;
    auto& state = item->State;
    constexpr radray::gpu::PrimitiveTopology kModes[]{
        radray::gpu::PrimitiveTopology::TriangleList,
        radray::gpu::PrimitiveTopology::LineList,
        radray::gpu::PrimitiveTopology::LineStrip,
        radray::gpu::PrimitiveTopology::TriangleStrip,
    };
    state.Primitive.Topology = kModes[topology];
    state.Primitive.StripIndexFormat.reset();
    state.Primitive.UnclippedDepth = false;
    state.Primitive.FaceClockwise = radray::gpu::FrontFace::CW;
    state.Primitive.Cull = (flags & 1) ? radray::gpu::CullMode::Back : radray::gpu::CullMode::None;
    state.Primitive.Poly = (flags & 2) ? radray::gpu::PolygonMode::Line : radray::gpu::PolygonMode::Fill;
    if (compare < 8) {
        state.Depth = radray::gpu::DepthStencilState{
            .DepthCompare = radray::gpu::CompareFunction(compare),
            .DepthBias = {int32_t(bias), slope, 0},
            .DepthTestEnable = true,
            .DepthWriteEnable = w[3] != 0,
        };
    }
    w += 9;
    for (uint32_t i = 0; i < bindings; ++i, w += 3) {
        if (w[0] >= device.GetCapabilities().Limits.MaxVertexInputBindings || !w[1] || w[2] > 1) return {};
        state.Vertices.push_back({w[0], w[1], w[2] ? radray::gpu::VertexStepMode::Instance : radray::gpu::VertexStepMode::Vertex});
    }
    using Inputs = decltype(item->Program->Program->Artifact().VertexInputs());
    auto inputs = material ? Inputs{} : item->Program->Program->Artifact().VertexInputs();
    for (uint32_t i = 0; i < attributes; ++i, w += 4) {
        if (!w[3] || w[3] > uint32_t(radray::gpu::VertexFormat::FLOAT32X4)) return {};
        if (material) {
            item->_materialKey.VertexAttributes.push_back({w[0], w[2], "TEXCOORD", w[1], radray::gpu::VertexFormat(w[3])});
            continue;
        }
        auto found = std::find_if(inputs.begin(), inputs.end(), [&](const auto& a) { return a.SemanticIndex == w[1]; });
        if (found != inputs.end()) {
            state.Attributes.push_back({w[0], w[2], "TEXCOORD", w[1], radray::gpu::VertexFormat(w[3]), found->Location});
        }
    }
    if (state.Attributes.size() != inputs.size()) {
        RADRAY_ERR_LOG("Incomplete vertex interface for {}: supplied={} required={}", desc.program, state.Attributes.size(), inputs.size());
        return {};
    }
    for (uint32_t i = 0; i < colors; ++i, w += 9) {
        auto format = ToTextureFormat(rn_pixel_format(w[0]));
        if (format == radray::gpu::TextureFormat::UNKNOWN || radray::gpu::IsDepthStencilFormat(format) || w[1] > 15 || w[2] > 1) return {};
        auto target = radray::gpu::ColorTargetState::Default(format);
        target.WriteMask = radray::gpu::ColorWrite(w[1]);
        if (w[2]) {
            if (w[3] > 12 || w[4] > 12 || w[5] > 4 || w[6] > 12 || w[7] > 12 || w[8] > 4) return {};
            target.Blend = radray::gpu::BlendState{
                {radray::gpu::BlendFactor(w[3]), radray::gpu::BlendFactor(w[4]), radray::gpu::BlendOperation(w[5])},
                {radray::gpu::BlendFactor(w[6]), radray::gpu::BlendFactor(w[7]), radray::gpu::BlendOperation(w[8])},
            };
        }
        state.Colors.push_back(target);
    }
    return item;
}
}  // namespace raynium
