#include <luciora/pipeline/kernel_pass.h>

#include <algorithm>
#include <type_traits>

#include <radray/logger.h>
#include <luciora/graph/resource_uploads.h>

namespace luciora {
namespace {
bool Writable(radray::gpu::BindingKind kind) {
    using radray::gpu::BindingKind;
    return kind == BindingKind::RWTexture || kind == BindingKind::RWRawBuffer ||
           kind == BindingKind::RWTypedBuffer || kind == BindingKind::RWStructuredBuffer;
}
}  // namespace

KernelPass::KernelPass(SrpShaderLibrary& library, const SrpMaterialPass& pass, uint32_t variant)
    : _library(&library), _pass(&pass), _variant(variant) {}

std::optional<KernelPass> KernelPass::Create(SrpShaderLibrary& library, const SrpMaterialPass& pass, uint32_t variant,
                                             std::span<const Binding> inputs, std::span<const radray::byte> push) {
    const auto& asset = *pass.Shader.Get();
    const auto iface = asset.GetVariantInterface(variant);
    if (!iface || !iface->VertexInputs.empty() || iface->ActivePushConstants.size() > 1 ||
        (iface->Stages != radray::gpu::ShaderStage::Graphics && iface->Stages != radray::gpu::ShaderStage::Compute)) return {};
    KernelPass result(library, pass, variant);
    result._compute = iface->Stages == radray::gpu::ShaderStage::Compute;
    result._layout = library.Layout(pass, variant).Release();
    if (!result._layout) return {};
    if (!iface->ActivePushConstants.empty()) {
        result._pushId = iface->ActivePushConstants.front();
        const auto& constants = asset.GetLayoutDesc().PushConstants;
        auto it = std::ranges::find_if(constants, [&](const auto& c) { return c.Push.PushId == result._pushId; });
        if (it == constants.end() || it->Push.Size != push.size()) return {};
        result._push.assign(push.begin(), push.end());
    } else if (!push.empty())
        return {};
    for (const auto& input : inputs) {
        const auto loc = asset.FindBinding(input.Name);
        if (!loc || std::ranges::find(iface->ActiveBindings, loc->Reference) == iface->ActiveBindings.end()) continue;
        using radray::gpu::BindingKind;
        const auto kind = loc->Kind;
        if (loc->Reference.GroupSlot >= result._sets.size() || loc->Count != 1 ||
            std::ranges::any_of(result._bindings, [&](const auto& old) { return old.Location.Reference == loc->Reference; }) ||
            int(input.Texture.IsValid()) + int(input.Buffer.IsValid()) + int(input.Input != UINT32_MAX) + int(input.Sampler != nullptr) != 1 ||
            (input.ReadWrite && !Writable(kind))) return {};
        if (input.Input != UINT32_MAX) {
            if (result._compute || kind != BindingKind::Texture) return {};
            result._pixelLocal = true;
        } else if (input.Texture.IsValid()) {
            if (kind != BindingKind::Texture && kind != BindingKind::RWTexture) return {};
        } else if (input.Sampler) {
            if (kind != BindingKind::Sampler) return {};
        } else if (kind == BindingKind::Sampler || kind == BindingKind::Texture || kind == BindingKind::RWTexture)
            return {};
        auto& entry = result._bindings.emplace_back(Entry{*loc, input});
        entry.Value.Name = {};
        if (kind == BindingKind::RWTexture) entry.Value.View.Usage = radray::gpu::TextureViewUsage::UnorderedAccess;
    }
    if (result._bindings.size() != iface->ActiveBindings.size()) {
        RADRAY_ERR_LOG("Missing active kernel input for {} variant {}", pass.LightMode, variant);
        return {};
    }
    return result;
}

bool KernelPass::Graphics(const radray::gpu::AttachmentSignature& signature, const radray::gpu::TiledStageTarget* target) {
    if (_compute || (_pixelLocal && !target)) return false;
    radray::GraphicsPsoKey key{};
    key.Shader = _pass->Shader.GetHandle();
    key.Variant = _variant;
    key.ExplicitLayout = _layout;
    key.Primitive.Cull = radray::gpu::CullMode::None;
    key.MultiSample.Count = signature.Samples;
    for (auto format : signature.Colors) key.ColorTargets.push_back(radray::gpu::ColorTargetState::Default(format));
    if (signature.DepthStencil)
        key.DepthStencil = radray::gpu::DepthStencilState{.Format = *signature.DepthStencil, .DepthCompare = radray::gpu::CompareFunction::Always};
    if (!_pass->State.Apply(key.Primitive, key.DepthStencil, key.ColorTargets)) return false;
    if (target && target->Layout->IsNativeTiled() && _pixelLocal) {
        if (!_pass->PixelLocalShader) return false;
        _layout = _library->Layout(*_pass, _variant, true).Release();
        if (!_layout) return false;
        key.PixelLocalVariant = radray::PixelLocalShaderVariant{_pass->PixelLocalShader.GetHandle(), _variant, _layout};
    }
    _graphics = _library->Graphics(key, target).Get();
    return _graphics != nullptr;
}

template <class Builder>
void KernelPass::Declare(Builder& pass) const {
    using radray::gpu::PipelineStage;
    constexpr radray::gpu::PipelineStages kStages = std::is_same_v<Builder, radray::RDGComputePassBuilder> ? radray::gpu::PipelineStages{PipelineStage::ComputeShader} : PipelineStage::VertexShader | PipelineStage::PixelShader;
    for (const auto& [location, input] : _bindings) {
        if (input.Texture.IsValid()) {
            if (input.ReadWrite)
                pass.ReadWriteTexture(input.Texture, input.View.Range);
            else if (Writable(location.Kind))
                pass.WriteTexture(input.Texture, input.View.Range);
            else
                pass.ReadTexture(input.Texture, input.View.Range, radray::gpu::TextureSyncState::ShaderRead(kStages));
        } else if (input.Buffer.IsValid()) {
            if (input.ReadWrite)
                pass.ReadWriteBuffer(input.Buffer);
            else if (Writable(location.Kind))
                pass.WriteBuffer(input.Buffer);
            else if (location.Kind == radray::gpu::BindingKind::CBuffer)
                pass.ReadBuffer(input.Buffer, radray::gpu::BufferSyncState::CBuffer(kStages));
            else
                pass.ReadBuffer(input.Buffer, radray::gpu::BufferSyncState::ShaderRead(kStages));
        }
    }
}

bool KernelPass::Prepare(KernelPass& pass, radray::RDGPrepareContext& ctx) noexcept try {
    FrameParameterBindings groups(ctx.GetSlot());
    for (const auto& [location, input] : pass._bindings) {
        auto& values = groups.Group(location.Reference.GroupSlot);
        const auto id = location.Reference.BindingId;
        if (input.Sampler)
            values.push_back({id, 0, input.Sampler});
        else if (input.Buffer.IsValid()) {
            auto slice = ctx.ResolveBuffer(input.Buffer);
            if (!slice.Buffer || slice.Size < location.BufferByteSize) return false;
            if (location.Kind == radray::gpu::BindingKind::CBuffer)
                values.push_back(FrameConstantBinding(id, slice));
            else if (location.Kind == radray::gpu::BindingKind::TypedBuffer || location.Kind == radray::gpu::BindingKind::RWTypedBuffer)
                values.push_back({id, 0, radray::gpu::ShaderTexelBufferBinding{slice.Buffer.Get(), {slice.Offset, slice.Size}, input.View.Format}});
            else
                values.push_back({id, 0, radray::gpu::ShaderBufferBinding{slice.Buffer.Get(), {slice.Offset, slice.Size}, input.Stride}});
        } else {
            auto descriptor = input.View;
            const auto& srgb = pass._pass->State.SrgbTextures;
            if (input.Texture.IsValid() && std::ranges::find(srgb, location.Reference) != srgb.end())
                descriptor.Format = SamplingFormat(ctx.Resolve(input.Texture).GetDesc().Format, true);
            auto view = input.Input != UINT32_MAX ? ctx.ResolvePixelLocal(input.Input) : ctx.ResolveView(input.Texture, descriptor);
            if (!view) return false;
            values.push_back({id, 0, view.Get()});
        }
    }
    for (uint32_t i = 0; i < pass._sets.size(); ++i) {
        auto& values = groups.Group(i);
        if (values.empty()) continue;
        EnsureOrderedBindings(values);
        auto layout = pass._layout->GetGroupLayout(i).Release();
        if (!layout) return false;
        pass._sets[i] = ctx.GetSlot().AcquireParameterSet(layout, values).Get();
        if (!pass._sets[i]) return false;
    }
    return true;
} catch (...) {
    RADRAY_ERR_LOG("Unable to prepare bindings for kernel {}", pass._pass->LightMode);
    return false;
}

bool KernelPass::Bind(radray::gpu::CommandEncoder& encoder) const noexcept {
    for (uint32_t i = 0; i < _sets.size(); ++i)
        if (_sets[i]) encoder.BindShaderParameterSet(i, _sets[i]);
    return _push.empty() || encoder.SetPushConstants(_pushId, 0, _push);
}

bool KernelPass::Draw(const KernelPass& pass, radray::RDGRasterPassContext& ctx) noexcept {
    auto& encoder = ctx.GetEncoder();
    encoder.SetViewport({float(pass._area.X), float(pass._area.Y), float(pass._area.Width), float(pass._area.Height), 0, 1});
    encoder.SetScissor(pass._area);
    encoder.BindGraphicsPipelineState(pass._graphics);
    if (!pass.Bind(encoder)) return false;
    encoder.Draw(pass._vertices, pass._instances, 0, 0);
    return encoder.IsValid();
}

bool KernelPass::Dispatch(const KernelPass& pass, radray::RDGComputePassContext& ctx) noexcept {
    auto& encoder = ctx.GetEncoder();
    encoder.BindComputePipelineState(pass._computeState);
    if (!pass.Bind(encoder)) return false;
    encoder.Dispatch(pass._groups[0], pass._groups[1], pass._groups[2]);
    return encoder.IsValid();
}

bool KernelPass::AddFullscreenRaster(radray::RDGBuilder& graph, std::string_view name, radray::Rect area,
                                     std::span<const Target> colors, const Target* depth) && {
    return std::move(*this).AddProceduralRaster(graph, name, area, colors, depth, 3, 1);
}

bool KernelPass::AddProceduralRaster(radray::RDGBuilder& graph, std::string_view name, radray::Rect area,
                                     std::span<const Target> colors, const Target* depth, uint32_t vertices, uint32_t instances) && {
    if (!vertices || !instances) return false;
    _vertices = vertices;
    _instances = instances;
    radray::gpu::AttachmentSignature signature;
    for (const auto& target : colors) {
        auto texture = graph.GetTextureDescriptor(target.Texture);
        if (!texture || (!signature.Colors.empty() && texture->SampleCount != signature.Samples)) return false;
        signature.Colors.push_back(texture->Format);
        signature.Samples = texture->SampleCount;
    }
    if (depth) {
        auto texture = graph.GetTextureDescriptor(depth->Texture);
        if (!texture || (!colors.empty() && texture->SampleCount != signature.Samples)) return false;
        signature.DepthStencil = texture->Format;
        signature.Samples = texture->SampleCount;
    }
    if (!Graphics(signature, nullptr)) return false;
    _area = area;
    auto pass = graph.AddRasterPass(name, std::move(*this), [](auto& builder, KernelPass& data) { data.Declare(builder); }, Draw, Prepare);
    pass.SetRenderArea(area);
    for (uint32_t i = 0; i < colors.size(); ++i) {
        const auto& target = colors[i];
        pass.WriteColor(i, target.Texture, target.Load, target.Store, target.Clear, target.Slice);
    }
    if (depth) pass.SetDepthStencil(depth->Texture, radray::gpu::TextureSyncState::DepthStencilWrite(), depth->Load, depth->Store,
                                    radray::gpu::LoadAction::DontCare, radray::gpu::StoreAction::Discard, {depth->Clear.Value[0], 0}, depth->Slice);
    return true;
}

void KernelPass::DeclareFullColorOverwrite(uint32_t attachment) {
    _fullColor = attachment;
}

bool KernelPass::RecordTiledFullscreenStage(radray::RDGTiledPassBuilder& group, std::string_view name, radray::Rect area,
                                            const radray::gpu::TiledStageTarget& target, std::span<KernelPass> kernels) {
    if (kernels.empty() || !target.Layout || target.Index >= target.Layout->GetDescription().Stages.size()) return false;
    struct Stage {
        radray::InlineVector<KernelPass, 2> Draws;
    };
    Stage stage;
    for (auto& kernel : kernels) {
        if (!kernel.Graphics(target.Layout->StageSignature(target.Index), &target)) return false;
        kernel._area = area;
        stage.Draws.push_back(std::move(kernel));
    }
    group.AddStage(name, std::move(stage), [](auto& builder, Stage& data) {
        for (auto& kernel : data.Draws) {
            kernel.Declare(builder);
            if (kernel._fullColor != UINT32_MAX) builder.DeclareFullOverwrite(kernel._fullColor, radray::gpu::TextureAspect::Color);
        } }, +[](const Stage& data, radray::RDGRasterPassContext& ctx) noexcept {
        for (const auto& kernel : data.Draws) if (!Draw(kernel,ctx)) return false;
        return true; }, +[](Stage& data, radray::RDGPrepareContext& ctx) noexcept {
        for (auto& kernel : data.Draws) if (!Prepare(kernel,ctx)) return false;
        return true; });
    return true;
}

bool KernelPass::AddCompute(radray::RDGBuilder& graph, std::string_view name, radray::array<uint32_t, 3> groups) && {
    if (!_compute || std::ranges::find(groups, 0u) != groups.end()) return false;
    _groups = groups;
    _computeState = _library->Compute({_pass->Shader.GetHandle(), _variant, _layout}).Get();
    if (!_computeState) return false;
    graph.AddComputePass(name, std::move(*this), [](auto& builder, KernelPass& data) { data.Declare(builder); }, Dispatch, Prepare);
    return true;
}
}  // namespace luciora
