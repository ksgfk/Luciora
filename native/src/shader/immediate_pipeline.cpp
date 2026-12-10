#include <luciora/shader/immediate_pipeline.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <optional>
#include <utility>

#include <radray/logger.h>

namespace luciora {
bool ImmediatePipeline::UsesTerrainDrawIds() const noexcept {
    const radray::gpu::VertexBufferLayout logical{1, 32, radray::gpu::VertexStepMode::Instance};
    return _mode == "luciora:vanilla_compat" && (_mask & ~kLinearWorld) == 1 && std::ranges::find(State.Vertices, logical) != State.Vertices.end();
}

bool ImmediatePipeline::SupportsResidentTerrain() const noexcept {
    using Step = radray::gpu::VertexStepMode;
    const radray::gpu::VertexBufferLayout mesh{0, 28, Step::Vertex}, instances{1, 16, Step::Instance};
    return _mode == "luciora:vanilla_compat" && (_mask & ~kLinearWorld) == 1 && State.Primitive.Topology == radray::gpu::PrimitiveTopology::TriangleList &&
           State.Vertices.size() == 2 && std::ranges::find(State.Vertices, mesh) != State.Vertices.end() &&
           (UsesTerrainDrawIds() || std::ranges::find(State.Vertices, instances) != State.Vertices.end());
}

ImmediatePipeline* ImmediatePipeline::LinearWorldProgram() {
    if (_linearWorld) return _linearWorld.get();
    if (!_library || (_mask & kLinearWorld) || !_library->Find(_material, _mode, _mask | kLinearWorld)) return this;
    auto linear = radray::make_unique<ImmediatePipeline>();
    linear->State = State;
    linear->_materialKey.VertexAttributes = _materialKey.VertexAttributes;
    linear->_library = _library;
    linear->_material = _material;
    linear->_mask = _mask | kLinearWorld;
    linear->_mode = _mode;
    linear->_variant = _variant;
    _linearWorld = std::move(linear);
    return _linearWorld.get();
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
    if ((_mask & kLinearWorld) && _mode != "luciora:vanilla_compat" && _mode != "luciora:immediate") {
        for (std::string_view name : {"Sampler0", "Sampler1", "Sampler2", "Atlas", "Lightmap", "GlintSampler"}) {
            // Monochrome glyphs use the red channel as coverage.
            if (name == "Sampler0" && _variant.find("GLYPH=GRAYSCALE") != _variant.npos) continue;
            const auto entry = asset->FindBinding(name);
            if (entry && entry->Kind == radray::gpu::BindingKind::Texture) program->DiffuseTextures.push_back(entry->Reference);
        }
    }
    if (_mode != "luciora:immediate" && _mode != "luciora:vanilla_compat") {
        const auto view = asset->FindBinding("PerView");
        if (view && view->Reference.GroupSlot == 0 && view->Kind == radray::gpu::BindingKind::CBuffer && view->Count == 1 &&
            view->BufferByteSize <= sizeof(lc_world_state) && std::ranges::find(iface->ActiveBindings, view->Reference) != iface->ActiveBindings.end())
            program->PerViewSlot = view->Reference.BindingId;
    }
    auto drawBases = asset->FindBinding("LcDrawParams");
    const bool extended = bool(drawBases);
    if (!drawBases) drawBases = asset->FindBinding("LcDrawBases");
    if (State.Points) {
        auto slot = [&](std::string_view name, radray::gpu::BindingKind kind) -> std::optional<uint32_t> {
            auto b = asset->FindBinding(name);
            if (!b || b->Reference.GroupSlot != 3 || b->Kind != kind || b->Count != 1 ||
                std::ranges::find(iface->ActiveBindings, b->Reference) == iface->ActiveBindings.end())
                return {};
            return b->Reference.BindingId;
        };
        program->PointParams = slot("LcDrawParams", radray::gpu::BindingKind::CBuffer);
        program->PointIndices = slot("LcPointIndices", radray::gpu::BindingKind::RawBuffer);
        for (size_t i = 0; i < program->PointVertices.size(); ++i)
            program->PointVertices[i] = slot(radray::format("LcPointVertex{}", i), radray::gpu::BindingKind::RawBuffer);
    }
    if (_mode == "luciora:vanilla_compat" && (_mask & ~kLinearWorld) == 1) {
        const auto frame = asset->FindBinding("LcTerrainFrame");
        if (frame && std::ranges::find(iface->ActiveBindings, frame->Reference) != iface->ActiveBindings.end()) {
            if (frame->Kind != radray::gpu::BindingKind::CBuffer || frame->BufferByteSize != 224 || frame->Count != 1) return false;
            program->ResidentFrame = frame->Reference;
        }
        const auto quads = asset->FindBinding("LcOriginalQuads");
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
        if (!State.Points && pass->UsesD3D12DrawBases && drawBases && drawBases->Reference == ref && ref.GroupSlot == 3 &&
            asset->GetBackend() == radray::gpu::GpuBackend::D3D12) {
            if (drawBases->Kind != radray::gpu::BindingKind::CBuffer || drawBases->BufferByteSize > (extended ? 96u : 16u) ||
                std::ranges::count(iface->ActiveBindings, ref.GroupSlot, &radray::shader::ShaderBindingReference::GroupSlot) != 1)
                return false;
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
        if (ref.BindingId < 64)
            program->RequiredMask[ref.GroupSlot] |= uint64_t{1} << ref.BindingId;
        else
            program->HasHighBindings = true;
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

ImmediatePipeline* ImmediatePipeline::SelectWorldMode(std::string_view mode, lc_world_draw_origin origin) {
    if (mode.empty()) {
        if (origin != LC_WORLD_ORIGIN_NATIVE && _mode == "luciora:immediate" && _library &&
            _library->Find(_material, "luciora:vanilla_compat", _mask))
            mode = "luciora:vanilla_compat";
        else
            return this;
    }
    if (origin == LC_WORLD_ORIGIN_CUSTOM && mode != "luciora:vanilla_compat") return nullptr;
    if (mode == _mode || (mode == "luciora:vanilla_compat" && origin != LC_WORLD_ORIGIN_NATIVE &&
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
    radray::gpu::TextureFormat depthFormat, const RasterPassTargets& targets, bool compactTerrain) {
    for (const auto& entry : _states) {
        if (entry.CompactTerrain == compactTerrain && entry.Overlay == targets.Overlay && entry.Depth == depthFormat && std::ranges::equal(entry.Colors, targets.Formats)) return entry.State;
    }
    std::optional<radray::gpu::DepthStencilState> depth;
    if (depthFormat != radray::gpu::TextureFormat::UNKNOWN) {
        depth = State.Depth.value_or(radray::gpu::DepthStencilState{.DepthCompare = radray::gpu::CompareFunction::Always});
        depth->Format = depthFormat;
    } else if (State.Depth) {
        return nullptr;
    }
    {
        for (size_t i = 0; i < State.Colors.size(); ++i)
            _materialKey.ColorTargets[i].Format = targets.Formats[i];
        _materialKey.DepthStencil = depth;
        radray::gpu::GraphicsPipelineState* state{};
        if (targets.Overlay != OverlayBlend::None) {
            auto key = _materialKey;
            if (key.DepthStencil) key.DepthStencil->DepthWriteEnable = false;
            auto& color = key.ColorTargets.front();
            using radray::gpu::BlendFactor;
            using radray::gpu::BlendOperation;
            if (targets.Overlay == OverlayBlend::CrosshairMask) {
                color.Blend.reset();
                color.WriteMask = radray::gpu::ColorWrite::All;
            } else if (targets.Overlay == OverlayBlend::Attenuate) {
                color.WriteMask = radray::gpu::ColorWrite::Color;
            } else if (color.Blend) {
                const bool additive = color.Blend->Color.Dst == BlendFactor::One;
                color.Blend->Alpha = additive ? radray::gpu::BlendComponent{BlendFactor::Zero, BlendFactor::One, BlendOperation::Add}
                                              : radray::gpu::BlendComponent{BlendFactor::One, BlendFactor::OneMinusSrcAlpha, BlendOperation::Add};
                color.WriteMask = radray::gpu::ColorWrite::All;
            }
            state = _library->Graphics(key).Get();
        } else if (compactTerrain) {
            auto key = _materialKey;
            for (auto& stream : key.VertexLayouts)
                if (stream.Binding == 0) stream.ArrayStride = 24;
            for (auto& a : key.VertexAttributes) {
                if (a.BufferBinding != 0) continue;
                if (a.Offset == 0 && a.Format == radray::gpu::VertexFormat::FLOAT32X3)
                    a.Format = radray::gpu::VertexFormat::FLOAT16X4;
                else if (a.Offset >= 12)
                    a.Offset -= 4;
                else
                    return nullptr;
            }
            state = _library->Graphics(key).Get();
        } else {
            state = _library->Graphics(_materialKey).Get();
        }
        if (!state) RADRAY_ERR_LOG("Cannot create material {} graphics pipeline for {} variant {}", _material, _mode, _variant);
        if (state) {
            auto& entry = _states.emplace_back();
            entry.CompactTerrain = compactTerrain;
            entry.Overlay = targets.Overlay;
            entry.Depth = depthFormat;
            entry.Colors.assign(targets.Formats.begin(), targets.Formats.end());
            entry.State = state;
        }
        return state;
    }
}

radray::unique_ptr<ImmediatePipeline> ImmediatePipeline::Create(
    radray::gpu::Device& device,
    const lc_pipeline_desc& desc,
    SrpShaderLibrary& library) {
    if (desc.struct_size != sizeof(desc) || !desc.program || !desc.words || desc.word_count < 9) return {};
    const auto* w = desc.words;
    const uint32_t topology = w[0];
    const uint32_t flags = w[1];
    const uint32_t compare = w[2];
    const uint32_t bindings = w[6];
    const uint32_t attributes = w[7];
    const uint32_t colors = w[8];
    if (topology > 3 || flags > 7 || compare > 8 || w[3] > 1 || bindings > device.GetCapabilities().Limits.MaxVertexInputBindings ||
        attributes > 32 || colors > device.GetCapabilities().Limits.MaxColorAttachments ||
        desc.word_count != 9ull + 3ull * bindings + 4ull * attributes + 9ull * colors) {
        return {};
    }
    const auto bias = std::bit_cast<float>(w[4]);
    const auto slope = std::bit_cast<float>(w[5]);
    if (!std::isfinite(bias) || double(bias) < INT32_MIN || double(bias) > INT32_MAX || !std::isfinite(slope)) return {};
    auto item = radray::make_unique<ImmediatePipeline>();
    if (!desc.material || !desc.light_mode || !*desc.light_mode || !desc.variant || !*desc.variant || desc.shader_pack_size) return {};
    item->_library = &library;
    item->_material = desc.material;
    item->_mode = desc.light_mode;
    item->_variant = desc.variant;
    item->_mask = desc.keyword_mask;
    auto& state = item->State;
    constexpr radray::gpu::PrimitiveTopology kModes[]{
        radray::gpu::PrimitiveTopology::TriangleList,
        radray::gpu::PrimitiveTopology::LineList,
        radray::gpu::PrimitiveTopology::LineStrip,
        radray::gpu::PrimitiveTopology::TriangleStrip,
    };
    state.Points = (flags & 4u) != 0;
    if (state.Points && (topology || attributes || bindings)) return {};
    state.Primitive.Topology = kModes[topology];
    state.Primitive.StripIndexFormat.reset();
    state.Primitive.UnclippedDepth = false;
    state.Primitive.FaceClockwise = radray::gpu::FrontFace::CW;
    state.Primitive.Cull = (flags & 1) ? radray::gpu::CullMode::Back : radray::gpu::CullMode::None;
    SetPolygonMode(state.Primitive, device, (flags & 2) != 0);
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
    for (uint32_t i = 0; i < attributes; ++i, w += 4) {
        if (!w[3] || w[3] > uint32_t(radray::gpu::VertexFormat::FLOAT32X4)) return {};
        item->_materialKey.VertexAttributes.push_back({w[0], w[2], "TEXCOORD", w[1], radray::gpu::VertexFormat(w[3])});
    }
    for (uint32_t i = 0; i < colors; ++i, w += 9) {
        auto format = ToTextureFormat(lc_pixel_format(w[0]));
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

std::string_view ImmediatePipeline::LightMode() const noexcept { return _mode; }
}  // namespace luciora
