#include <luciora/shader/immediate_pipeline.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <optional>
#include <utility>

#include <radray/logger.h>
#include <luciora/pipeline/pass_layout.h>

namespace luciora {
bool ImmediatePipeline::UsesTerrainDrawIds() const noexcept {
    const radray::gpu::VertexBufferLayout logical{0, 40, radray::gpu::VertexStepMode::Instance};
    return (_mask & 1) != 0 && std::ranges::find(State.Vertices, logical) != State.Vertices.end();
}

bool ImmediatePipeline::SupportsResidentTerrain() const noexcept {
    return UsesTerrainDrawIds() && State.Vertices.size() == 1 &&
           State.Primitive.Topology == radray::gpu::PrimitiveTopology::TriangleList;
}

ImmediatePipeline* ImmediatePipeline::SelectStage(const RasterPassTargets& targets) {
    if (_compatible && !targets.World && (!targets.Stage || *_compatible != *targets.Stage)) return nullptr;
    if (!targets.Stage || !targets.Stage->Layout->IsNativeTiled() || _pixelLocal) return this;
    if (_local) return _local.get();
    const auto* pass = _library->Find(_material, _mode, _mask);
    if (!pass || !pass->PixelLocalShader) return this;
    auto local = radray::make_unique<ImmediatePipeline>();
    local->State = State;
    local->_materialKey.VertexAttributes = _materialKey.VertexAttributes;
    local->_library = _library;
    local->_material = _material;
    local->_mode = _mode;
    local->_sourceMode = _sourceMode;
    local->_mask = _mask;
    local->_variant = _variant;
    local->_pixelLocal = true;
    _local = std::move(local);
    return _local.get();
}

bool ImmediatePipeline::Prewarm() {
    if (!_compatible || !_library->IsRegistered(_material)) return true;
    const auto& signature = _compatible->Layout->StageSignature(_compatible->Index);
    RasterPassTargets target{.Formats = signature.Colors, .Stage = &*_compatible};
    auto* selected = SelectStage(target);
    return selected && selected->ResolveProgram() && selected->Accepts(target) &&
           selected->Resolve(signature.DepthStencil.value_or(radray::gpu::TextureFormat::UNKNOWN), target);
}

bool ImmediatePipeline::ResolveProgram() {
    if (Program) return true;
    const auto* pass = _library->Find(_material, _mode, _mask);
    if (!pass) return false;
    auto variant = pass->FindVariant(_variant);
    if (!variant) return false;
    const auto* asset = (_pixelLocal ? pass->PixelLocalShader : pass->Shader).Get().Get();
    auto iface = asset->GetVariantInterface(*variant);
    if (!iface || iface->Stages != radray::gpu::ShaderStage::Graphics || iface->ActivePushConstants.size() > 1) return false;
    auto layout = _library->Layout(*pass, *variant, _pixelLocal).Release();
    if (!layout) return false;
    auto program = radray::make_unique<RasterProgram>();
    if (!_sourceMode.empty()) {
        const auto* source = _library->Find(_material, _sourceMode, _mask);
        if (!source || !program->MapWorldBindings(*source->Shader.Get(), *asset, *iface)) return false;
    }
    _state = &pass->State;
    program->DiffuseTextures.assign(_state->SrgbTextures.begin(), _state->SrgbTextures.end());
    if (_mode != "luciora:immediate" && _mode != "luciora:vanilla_compat") {
        program->Globals = WorldViewGlobals::Reflect(*asset, *iface);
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
        program->PointIndices = slot("LcPointIndices", radray::gpu::BindingKind::TypedBuffer);
        for (size_t i = 0; i < program->PointVertices.size(); ++i)
            program->PointVertices[i] = slot(radray::format("LcPointVertex{}", i), radray::gpu::BindingKind::TypedBuffer);
    }
    if (SupportsResidentTerrain()) {
        const auto packed = asset->FindBinding("LcPackedTerrain");
        if (packed && std::ranges::find(iface->ActiveBindings, packed->Reference) != iface->ActiveBindings.end()) {
            if ((packed->Reference.GroupSlot != 0 && packed->Reference.GroupSlot != 2) || packed->Kind != radray::gpu::BindingKind::TypedBuffer || packed->Count != 1) return false;
            program->PackedTerrain = packed->Reference;
        }
        const auto frame = asset->FindBinding("LcTerrainParams");
        if (frame && std::ranges::find(iface->ActiveBindings, frame->Reference) != iface->ActiveBindings.end()) {
            if (frame->Kind != radray::gpu::BindingKind::CBuffer || frame->BufferByteSize != 32 || frame->Count != 1) return false;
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
    if (_pixelLocal) {
        _materialKey.PixelLocalVariant = radray::PixelLocalShaderVariant{pass->PixelLocalShader.GetHandle(), *variant, std::move(layout)};
        _materialKey.ExplicitLayout = _library->Layout(*pass, *variant).Release();
        if (!_materialKey.ExplicitLayout) return false;
    } else {
        _materialKey.ExplicitLayout = std::move(layout);
    }
    _materialKey.Primitive = State.Primitive;
    _materialKey.ColorTargets = State.Colors;
    _materialKey.VertexLayouts = State.Vertices;
    _materialProgram = std::move(program);
    Program = _materialProgram.get();
    return true;
}

ImmediatePipeline* ImmediatePipeline::SelectVanillaPass(luciora_gpu_world_draw_origin origin) {
    if (origin == LUCIORA_GPU_WORLD_ORIGIN_NATIVE || _mode != "luciora:immediate") return this;
    auto* compat = SelectWorldPass("luciora:vanilla_compat", false);
    return compat ? compat : this;
}

ImmediatePipeline* ImmediatePipeline::SelectGeometryPass(bool intrinsic) {
    return SelectWorldPass(intrinsic ? "luciora:urp_intrinsic" : "luciora:urp_geometry", true);
}

bool ImmediatePipeline::IsWaterCoverage() const noexcept {
    return _mode == "luciora:urp_water_bounds" || _mode == "luciora:urp_water_forward";
}

ImmediatePipeline* ImmediatePipeline::SelectWaterCoverage() {
    return SelectWorldPass(_mode == "luciora:oit_bounds" ? "luciora:urp_water_bounds" : "luciora:urp_water_forward", true);
}

ImmediatePipeline* ImmediatePipeline::SelectVelocity() {
    return SelectWorldPass("luciora:urp_velocity", true);
}

ImmediatePipeline* ImmediatePipeline::SelectShadowCaster() {
    return SelectWorldPass("luciora:urp_shadow", true);
}

ImmediatePipeline* ImmediatePipeline::SelectUrpPass(bool weather) {
    if (_mode.starts_with("luciora:urp_")) return this;
    std::string_view mode = "luciora:urp_forward";
    if (_mode == "luciora:immediate" && _library->Find(_material, "luciora:urp_unlit", _mask))
        mode = "luciora:urp_unlit";
    else if (_mode == "luciora:oit_bounds")
        mode = "luciora:urp_oit_bounds";
    else if (_mode == "luciora:oit_transmittance")
        mode = "luciora:urp_oit_transmittance";
    else if (_mode == "luciora:oit_accumulate")
        mode = "luciora:urp_oit_accumulate";
    if (weather) {
        const auto precipitation = mode == "luciora:urp_oit_bounds"          ? "luciora:urp_weather_oit_bounds"
                                   : mode == "luciora:urp_oit_transmittance" ? "luciora:urp_weather_oit_transmittance"
                                   : mode == "luciora:urp_oit_accumulate"    ? "luciora:urp_weather_oit_accumulate"
                                                                             : "luciora:urp_weather_forward";
        if (auto* effect = SelectWorldPass(precipitation, true)) return effect;
    }
    return SelectWorldPass(mode, true);
}

ImmediatePipeline* ImmediatePipeline::SelectWorldPass(std::string_view mode, bool remap) {
    const auto found = _worldPrograms.find(mode);
    if (found != _worldPrograms.end()) return found->second.get();
    const auto* pass = _library->Find(_material, mode, _mask);
    if (!pass) return nullptr;
    std::string_view variant = _variant;
    if (!pass->FindVariant(variant)) {
        if (remap || !pass->FindVariant("Default")) return nullptr;
        variant = "Default";
    }
    auto child = radray::make_unique<ImmediatePipeline>();
    child->State = State;
    child->_materialKey.VertexAttributes = _materialKey.VertexAttributes;
    child->_library = _library;
    child->_material = _material;
    child->_mask = _mask;
    child->_mode.assign(mode);
    if (remap) child->_sourceMode = _mode;
    child->_variant.assign(variant);
    if (mode.starts_with("luciora:urp_") && variant.find("GEOMETRY=INSTANCED") != std::string_view::npos && !_mode.starts_with("luciora:urp_") && _library->Find(_material, "luciora:urp_velocity", _mask)) {
        child->_materialKey.VertexAttributes.push_back({1, 72, "TEXCOORD", 12, radray::gpu::VertexFormat::UINT32X2});
    }
    auto* result = child.get();
    _worldPrograms.emplace(radray::string(mode), std::move(child));
    return result;
}

bool ImmediatePipeline::Accepts(const RasterPassTargets& targets) const noexcept {
    if (_state && !_state->Accepts(targets.Formats.size())) return false;
    if (targets.Formats.size() != State.Colors.size()) return targets.World && _state && _state->HasAttachments();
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
    // A material handle can outlive many renderer switches. PSO pointers are valid only in their owning generation.
    if (targets.World && _worldRevision != _library->WorldRevision()) {
        _worldStates.clear();
        _worldRevision = _library->WorldRevision();
    }
    auto& cache = targets.World ? _worldStates : _states;
    auto& shaders = targets.World ? _library->WorldLibrary() : *_library;
    for (const auto& entry : cache) {
        if (bool(entry.Stage) == bool(targets.Stage) && (!targets.Stage || *entry.Stage == *targets.Stage) &&
            entry.CompactTerrain == compactTerrain && entry.Depth == depthFormat && std::ranges::equal(entry.Colors, targets.Formats)) return entry.State;
    }
    std::optional<radray::gpu::DepthStencilState> depth;
    if (depthFormat != radray::gpu::TextureFormat::UNKNOWN) {
        depth = State.Depth.value_or(radray::gpu::DepthStencilState{.DepthCompare = radray::gpu::CompareFunction::Always});
        depth->Format = depthFormat;
    } else if (State.Depth) {
        return nullptr;
    }
    {
        _materialKey.ColorTargets = State.Colors;
        _materialKey.Primitive = State.Primitive;
        _materialKey.ColorTargets.resize(targets.Formats.size(), radray::gpu::ColorTargetState::Default(radray::gpu::TextureFormat::UNKNOWN));
        for (size_t i = 0; i < targets.Formats.size(); ++i)
            _materialKey.ColorTargets[i].Format = targets.Formats[i];
        _materialKey.DepthStencil = depth;
        if (_state && !_state->Apply(_materialKey.Primitive, _materialKey.DepthStencil, _materialKey.ColorTargets)) return nullptr;
        radray::gpu::GraphicsPipelineState* state{};
        if (compactTerrain) {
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
            state = shaders.Graphics(key, targets.Stage).Get();
        } else {
            state = shaders.Graphics(_materialKey, targets.Stage).Get();
        }
        if (!state) RADRAY_ERR_LOG("Cannot create material {} graphics pipeline for {} variant {}", _material, _mode, _variant);
        if (state) {
            auto& entry = cache.emplace_back();
            if (targets.Stage) entry.Stage = *targets.Stage;
            entry.CompactTerrain = compactTerrain;
            entry.Depth = depthFormat;
            entry.Colors.assign(targets.Formats.begin(), targets.Formats.end());
            entry.State = state;
        }
        return state;
    }
}

radray::unique_ptr<ImmediatePipeline> ImmediatePipeline::Create(
    radray::gpu::Device& device,
    const luciora_gpu_pipeline_desc& desc,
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
    if (desc.pass_layout) item->_compatible = radray::gpu::TiledStageTarget{desc.pass_layout->Impl->Compatible(), desc.subpass_index};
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
        auto format = ToTextureFormat(luciora_gpu_pixel_format(w[0]));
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

}  // namespace luciora
