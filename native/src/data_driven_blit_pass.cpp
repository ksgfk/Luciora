#include <raynium/data_driven_blit_pass.h>

#include <algorithm>
#include <cstring>
#include <tuple>

#include <radray/logger.h>
#include <raynium/frame_plan.h>
#include <raynium/frame_blackboard.h>
#include <raynium/frame_upload.h>
#include <raynium/scriptable_renderer.h>

namespace raynium {
namespace {
class Reader {
public:
    explicit Reader(std::span<const radray::byte> bytes) : _bytes(bytes) {}

    template <class T>
    bool Read(T& value) {
        if (sizeof(value) > _bytes.size()) return false;
        std::memcpy(&value, _bytes.data(), sizeof(value));
        _bytes = _bytes.subspan(sizeof(value));
        return true;
    }

    bool Blob(std::span<const radray::byte>& result) {
        uint32_t size{};
        if (!Read(size) || !size || size > _bytes.size()) return false;
        result = _bytes.first(size);
        _bytes = _bytes.subspan(size);
        return true;
    }

    bool Name(std::string_view& result) {
        std::span<const radray::byte> name;
        if (!Blob(name)) return false;
        result = {reinterpret_cast<const char*>(name.data()), name.size()};
        return result.find('\0') == result.npos;
    }

    bool AtPadding() const {
        return _bytes.size() < 8 && std::all_of(_bytes.begin(), _bytes.end(), [](auto b) { return b == radray::byte{}; });
    }

private:
    std::span<const radray::byte> _bytes;
};

struct BlitBinding {
    radray::shader::ShaderBindingReference Reference{};
    radray::RDGTextureHandle Texture;
    radray::RDGBufferHandle Constants;
    radray::gpu::SubresourceRange Range{0, 1, 0, 1, radray::gpu::TextureAspect::Color};
    bool Writable{};
};
struct BlitGroup {
    uint32_t Slot{};
    radray::gpu::ShaderParameterSet* Set{};
};
struct BlitData {
    SrpShaderLibrary* Library;
    const SrpMaterialPass* Material;
    uint32_t Variant;
    radray::gpu::TextureFormat Format;
    uint32_t Width, Height;
    std::span<BlitBinding> Bindings;
    std::span<BlitGroup> Groups;
    radray::gpu::GraphicsPipelineState* Pipeline{};
    radray::gpu::ComputePipelineState* Compute{};
    radray::array<uint32_t, 3> Dispatch{};
};

bool PrepareBlit(BlitData& pass, radray::RDGPrepareContext& ctx) noexcept {
    auto layout = pass.Library->Layout(*pass.Material, pass.Variant).Release();
    if (!layout) return false;
    if (pass.Dispatch[0]) {
        pass.Compute = pass.Library->Compute({pass.Material->Shader.GetHandle(), pass.Variant, layout}).Get();
        if (!pass.Compute) return false;
    } else {
        radray::GraphicsPsoKey key{};
        key.Shader = pass.Material->Shader.GetHandle();
        key.Variant = pass.Variant;
        key.ExplicitLayout = layout;
        key.Primitive.Cull = radray::gpu::CullMode::None;
        key.ColorTargets.push_back(radray::gpu::ColorTargetState::Default(pass.Format));
        pass.Pipeline = pass.Library->Graphics(key).Get();
        if (!pass.Pipeline) return false;
    }

    size_t groupCount = 0;
    auto pending = pass.Bindings;
    std::pmr::vector<radray::TransientParameterBinding> values(&ctx.GetSlot().GetScratchMemoryResource());
    while (!pending.empty()) {
        uint32_t slot = pending.front().Reference.GroupSlot;
        values.clear();
        do {
            auto& binding = pending.front();
            uint32_t id = binding.Reference.BindingId;
            if (binding.Texture.IsValid()) {
                auto view = ctx.ResolveView(binding.Texture, {
                    .Dim = radray::gpu::TextureDimension::Dim2D,
                    .Range = binding.Range,
                    .Usage = binding.Writable ? radray::gpu::TextureViewUsage::UnorderedAccess : radray::gpu::TextureViewUsage::Resource,
                });
                if (!view) return false;
                values.push_back({id, 0, view.Get()});
            } else {
                values.push_back(FrameConstantBinding(id, ctx.ResolveBuffer(binding.Constants)));
            }
            pending = pending.subspan(1);
        } while (!pending.empty() && pending.front().Reference.GroupSlot == slot);
        auto group = layout->GetGroupLayout(slot).Release();
        if (!group) return false;
        auto set = ctx.GetSlot().AcquireParameterSet(group, values);
        if (!set) return false;
        pass.Groups[groupCount++] = {slot, set.Get()};
    }
    pass.Groups = pass.Groups.first(groupCount);
    return true;
}

bool RecordBlit(const BlitData& pass, radray::RDGRasterPassContext& ctx) noexcept {
    auto& encoder = ctx.GetEncoder();
    encoder.SetViewport({0, 0, float(pass.Width), float(pass.Height), 0, 1});
    encoder.SetScissor({0, 0, pass.Width, pass.Height});
    encoder.BindGraphicsPipelineState(pass.Pipeline);
    for (auto& group : pass.Groups) encoder.BindShaderParameterSet(group.Slot, group.Set);
    encoder.Draw(3, 1, 0, 0);
    return encoder.IsValid();
}

bool RecordCompute(const BlitData& pass, radray::RDGComputePassContext& ctx) noexcept {
    auto& encoder = ctx.GetEncoder();
    encoder.BindComputePipelineState(pass.Compute);
    for (auto& group : pass.Groups) encoder.BindShaderParameterSet(group.Slot, group.Set);
    encoder.Dispatch(pass.Dispatch[0], pass.Dispatch[1], pass.Dispatch[2]);
    return encoder.IsValid();
}

void SortBindings(std::span<BlitBinding> bindings) {
    std::sort(bindings.begin(), bindings.end(), [](const auto& a, const auto& b) {
        return std::tie(a.Reference.GroupSlot, a.Reference.BindingId) < std::tie(b.Reference.GroupSlot, b.Reference.BindingId);
    });
}

template <class Builder>
void DeclareReads(Builder& pass, std::span<BlitBinding> bindings) {
    for (const auto& binding : bindings) {
        if (binding.Writable) continue;
        if (binding.Texture.IsValid()) pass.ReadTexture(binding.Texture);
        else pass.ReadBuffer(binding.Constants, radray::gpu::BufferState::CBuffer);
    }
}
}  // namespace

std::optional<DataDrivenBlitPass> DataDrivenBlitPass::Decode(std::span<const radray::byte> payload, rn_renderer* owner,
    std::pmr::memory_resource& memory, const SrpShaderLibrary* registrations) {
    DataDrivenBlitPass pass{};
    Reader reader(payload);
    rn_texture* destination{};
    uint32_t textures{}, constants{};
    if (!reader.Read(destination) || !reader.Read(pass._mask) || !reader.Read(textures) || !reader.Read(constants)) return std::nullopt;
    if (registrations) {
        if (!reader.Read(pass._material) || !registrations->IsRegistered(pass._material)) return std::nullopt;
    } else if (!reader.Name(pass._shader)) return std::nullopt;
    if (!reader.Name(pass._mode) || !reader.Name(pass._variant)) return std::nullopt;
    pass._destination = ResolveHandle(owner, destination);
    if (!pass._destination || !(destination->Flags & RN_TEXTURE_ATTACHMENT) || destination->Desc.ArrayLayers != 1) return std::nullopt;
    const auto format = destination->Desc.Format;
    if (radray::gpu::IsDepthStencilFormat(format) || radray::gpu::IsSintFormat(format) || radray::gpu::IsUintFormat(format)) return std::nullopt;

    const uint64_t count = uint64_t(textures) + constants;
    if (count > payload.size() / 10) return std::nullopt;
    pass._memory = &memory;
    pass._inputs = FrameArray<Input>(memory, size_t(count));
    for (size_t i = 0; i < count; ++i) {
        auto& input = pass._inputs[i];
        if (!reader.Name(input.Name)) return std::nullopt;
        if (i < textures) {
            rn_texture* texture{};
            if (!reader.Read(texture) || !(input.Texture = ResolveHandle(owner, texture)) || texture == destination ||
                texture->Desc.ArrayLayers != 1 || radray::gpu::IsDepthStencilFormat(texture->Desc.Format)) return std::nullopt;
        } else if (!reader.Blob(input.Constants) || input.Constants.size() > 65536) {
            return std::nullopt;
        }
    }
    std::sort(pass._inputs.begin(), pass._inputs.end(), [](const auto& a, const auto& b) { return a.Name < b.Name; });
    if (!reader.AtPadding() || std::adjacent_find(pass._inputs.begin(), pass._inputs.end(),
        [](const auto& a, const auto& b) { return a.Name == b.Name; }) != pass._inputs.end()) return std::nullopt;
    return pass;
}

void DataDrivenBlitPass::AddPass(radray::RDGBuilder& graph, FrameTextureImports& imports, SrpShaderLibrary& library) const {
    const auto* material = _material ? library.Find(_material, _mode, _mask) : library.Find(_shader, _mode, _mask);
    if (!material) return;
    auto variant = material->FindVariant(_variant);
    if (!variant) return;
    auto* asset = material->Shader.Get().Get();
    auto iface = asset->GetVariantInterface(*variant);
    using Stage = radray::gpu::ShaderStage;
    if (!iface || iface->Stages != (Stage::Vertex | Stage::Pixel) || !iface->VertexInputs.empty() ||
        !iface->ActivePushConstants.empty() || material->RenderState != "{}") {
        RADRAY_ERR_LOG("Unsupported fullscreen pass interface for {} / {}", _shader, _mode);
        return;
    }

    auto bindings = FrameArray<BlitBinding>(*_memory, iface->ActiveBindings.size());
    auto sources = FrameArray<const Input*>(*_memory, bindings.size());
    size_t used = 0;
    for (const auto& input : _inputs) {
        auto loc = asset->FindBinding(input.Name);
        if (!loc || std::find(iface->ActiveBindings.begin(), iface->ActiveBindings.end(), loc->Reference) == iface->ActiveBindings.end()) continue;
        using Kind = radray::gpu::BindingKind;
        if (used >= bindings.size() || loc->Count != 1 || loc->Kind != (input.Texture ? Kind::Texture : Kind::CBuffer) ||
            (!input.Texture && input.Constants.size() < loc->BufferByteSize)) {
            RADRAY_ERR_LOG("Incompatible fullscreen binding {} in {}", input.Name, _shader);
            return;
        }
        bindings[used].Reference = loc->Reference;
        sources[used++] = &input;
    }
    if (used != bindings.size()) {
        RADRAY_ERR_LOG("Missing active fullscreen binding in {} / {}", _shader, _mode);
        return;
    }
    for (size_t i = 0; i < used; ++i) {
        const auto& input = *sources[i];
        if (input.Texture) {
            bindings[i].Texture = imports.Import(input.Texture);
        } else {
            bindings[i].Constants = FrameConstantBuffer(graph, input.Constants);
        }
    }
    SortBindings(bindings);
    auto dst = imports.Import(_destination);
    auto pass = graph.AddRasterPass(_shader.empty() ? _mode : _shader, BlitData{&library, material, *variant, _destination->Desc.Format,
        _destination->Desc.Width, _destination->Desc.Height, bindings, FrameArray<BlitGroup>(*_memory, used)}, RecordBlit, PrepareBlit);
    DeclareReads(pass, bindings);
    pass.WriteColor(0, dst, radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store);
    if (_destination->Texture) graph.MarkOutput(dst);
}

void AddWorldImagePass(radray::RDGBuilder& graph, FrameBlackboard& images, SrpShaderLibrary& library,
                       const WorldImagePass& pass, std::pmr::memory_resource& memory) {
    const auto* material = library.Find(pass.Shader, pass.Mode, pass.Mask);
    if (!material) return;
    auto variant = material->FindVariant(pass.Variant);
    if (!variant) return;
    const bool compute = !pass.OutputBinding.empty();
    const auto* asset = material->Shader.Get().Get();
    const auto iface = asset->GetVariantInterface(*variant);
    using Stage = radray::gpu::ShaderStage;
    if (!iface || iface->Stages != (compute ? Stage::Compute : Stage::Graphics) ||
        !iface->VertexInputs.empty() || !iface->ActivePushConstants.empty() || material->RenderState != "{}") {
        RADRAY_ERR_LOG("Incompatible world image pass {}", pass.Mode);
        return;
    }
    auto bindings = FrameArray<BlitBinding>(memory, iface->ActiveBindings.size());
    size_t used = 0;
    using Kind = radray::gpu::BindingKind;
    auto active = [&](std::string_view name) {
        auto loc = asset->FindBinding(name);
        if (loc && std::ranges::find(iface->ActiveBindings, loc->Reference) == iface->ActiveBindings.end()) loc.reset();
        return loc;
    };
    for (const auto& input : pass.Inputs) {
        auto loc = active(input.Binding);
        if (!loc) continue;
        const bool texture = !input.Texture.empty();
        if (used == bindings.size() || loc->Count != 1 || loc->Kind != (texture ? Kind::Texture : Kind::CBuffer) ||
            (!texture && input.Constants.size() < loc->BufferByteSize)) {
            RADRAY_ERR_LOG("Incompatible world binding {} in {}", input.Binding, pass.Mode);
            return;
        }
        auto& binding = bindings[used++];
        binding.Reference = loc->Reference;
        if (texture) {
            auto src = images.Read(input.Texture);
            if (!src.Handle.IsValid()) return;
            if (compute && asset->GetBackend() == radray::gpu::GpuBackend::D3D12) src = images.Snapshot(src);
            if (!src.Handle.IsValid()) return;
            binding.Texture = src.Handle;
            binding.Range = {src.Layer, 1, src.Mip, 1, radray::gpu::IsDepthStencilFormat(src.Format) ? radray::gpu::TextureAspect::Depth : radray::gpu::TextureAspect::Color};
        } else binding.Constants = FrameConstantBuffer(graph, input.Constants);
    }
    if (const auto view = active("PerView"); view && view->Reference.GroupSlot == 0 && view->Kind == Kind::CBuffer &&
        view->Count == 1 && view->BufferByteSize <= sizeof(rn_world_state) &&
        std::ranges::none_of(pass.Inputs, [](const auto& input) { return input.Binding == "PerView"; })) {
        auto handle = images.ViewBuffer();
        if (!handle.IsValid()) return;
        auto& binding = bindings[used++];
        binding.Reference = view->Reference;
        binding.Constants = handle;
    }
    if (used + size_t(compute) != bindings.size()) {
        RADRAY_ERR_LOG("Missing world image binding in {}", pass.Mode);
        return;
    }
    if (compute) {
        auto output = active(pass.OutputBinding);
        if (!output || output->Count != 1 || output->Kind != Kind::RWTexture) {
            RADRAY_ERR_LOG("Invalid compute output {} in {}", pass.OutputBinding, pass.Mode);
            return;
        }
        bindings[used].Reference = output->Reference;
        bindings[used].Writable = true;
    }
    const auto dest = images.Output(pass.Output, compute);
    if (!dest.Handle.IsValid() || radray::gpu::IsDepthStencilFormat(dest.Format)) return;
    for (const auto& binding : bindings) if (binding.Texture == dest.Handle) {
        RADRAY_ERR_LOG("World image pass {} samples its own output", pass.Mode);
        return;
    }
    BlitData data{&library, material, *variant, dest.Format, dest.Width, dest.Height, bindings, FrameArray<BlitGroup>(memory, bindings.size())};
    if (compute) {
        const auto desc = graph.GetTextureDescriptor(dest.Handle);
        if (!desc) return;
        const bool copy = !desc->Usage.HasFlag(radray::gpu::TextureUse::UnorderedAccess);
        auto storage = copy ? images.Temporary(dest, true) : dest;
        if (!storage.Handle.IsValid()) return;
        if (copy) CopyRegion(graph, dest.Handle, dest.Region(), storage.Handle, storage.Region());
        bindings[used].Texture = storage.Handle;
        bindings[used].Range = {storage.Layer, 1, storage.Mip, 1, radray::gpu::TextureAspect::Color};
        SortBindings(bindings);
        data.Dispatch = pass.Groups;
        auto node = graph.AddComputePass(pass.Mode, data, RecordCompute, PrepareBlit);
        DeclareReads(node, bindings);
        node.ReadWriteTexture(storage.Handle);
        if (copy) CopyRegion(graph, storage.Handle, storage.Region(), dest.Handle, dest.Region());
    } else {
        SortBindings(bindings);
        auto node = graph.AddRasterPass(pass.Mode, data, RecordBlit, PrepareBlit);
        DeclareReads(node, bindings);
        node.WriteColor(0, dest.Handle, radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store, {},
                        radray::gpu::SubresourceRange{dest.Layer, 1, dest.Mip, 1, radray::gpu::TextureAspect::Color});
    }
    if (dest.External) graph.MarkOutput(dest.Handle);
}
}  // namespace raynium
