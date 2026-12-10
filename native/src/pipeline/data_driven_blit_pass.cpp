#include <luciora/pipeline/data_driven_blit_pass.h>

#include <algorithm>
#include <cstring>
#include <tuple>

#include <radray/logger.h>
#include <luciora/graph/frame_plan.h>
#include <luciora/graph/frame_upload.h>

namespace luciora {
namespace {
class Reader {
public:
    explicit Reader(std::span<const radray::byte> bytes) : _bytes(bytes) {}

    template <class T>
    bool Read(T& value) {
        static_assert(!std::is_pointer_v<T>);
        if (sizeof(value) > _bytes.size()) return false;
        std::memcpy(&value, _bytes.data(), sizeof(value));
        _bytes = _bytes.subspan(sizeof(value));
        return true;
    }

    template <class T>
    bool ReadHandle(T*& value) {
        uintptr_t raw{};
        if (!Read(raw)) return false;
        value = reinterpret_cast<T*>(raw);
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
};
struct BlitGroup {
    uint32_t Slot{};
    radray::gpu::ShaderParameterSet* Set{};
};
struct BlitData {
    const SrpShaderLibrary::FullscreenPass* Cached;
    uint32_t Width, Height;
    std::span<BlitBinding> Bindings;
    std::span<BlitGroup> Groups;
    radray::gpu::GraphicsPipelineState* Pipeline{};
};

// RDGBuilder::AddRasterPass requires a noexcept prepare callback; OOM in frame scratch terminates.
bool PrepareBlit(BlitData& pass, radray::RDGPrepareContext& ctx) noexcept {  // NOLINT(bugprone-exception-escape)
    const auto& layout = pass.Cached->Layout;
    pass.Pipeline = pass.Cached->Pipeline;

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
                                                                 .Usage = radray::gpu::TextureViewUsage::Resource,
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

void SortBindings(std::span<BlitBinding> bindings) {
    std::sort(bindings.begin(), bindings.end(), [](const auto& a, const auto& b) {
        return std::tie(a.Reference.GroupSlot, a.Reference.BindingId) < std::tie(b.Reference.GroupSlot, b.Reference.BindingId);
    });
}

void DeclareReads(radray::RDGRasterPassBuilder& pass, std::span<const BlitBinding> bindings) {
    for (const auto& binding : bindings) {
        if (binding.Texture.IsValid())
            pass.ReadTexture(binding.Texture);
        else
            pass.ReadBuffer(binding.Constants, radray::gpu::BufferState::CBuffer);
    }
}
}  // namespace

std::optional<DataDrivenBlitPass> DataDrivenBlitPass::Decode(std::span<const radray::byte> payload, lc_renderer* owner,
                                                             std::pmr::memory_resource& memory, const SrpShaderLibrary* registrations) {
    DataDrivenBlitPass pass{};
    Reader reader(payload);
    lc_texture* destination{};
    uint32_t textures{}, constants{};
    if (!reader.ReadHandle(destination) || !reader.Read(pass._mask) || !reader.Read(textures) || !reader.Read(constants)) return std::nullopt;
    if (registrations) {
        if (!reader.Read(pass._material) || !registrations->IsRegistered(pass._material)) return std::nullopt;
    } else if (!reader.Name(pass._shader))
        return std::nullopt;
    if (!reader.Name(pass._mode) || !reader.Name(pass._variant)) return std::nullopt;
    pass._destination = ResolveHandle(owner, destination);
    if (!pass._destination || !(destination->Flags & LC_TEXTURE_ATTACHMENT) || destination->Desc.ArrayLayers != 1) return std::nullopt;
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
            lc_texture* texture{};
            if (!reader.ReadHandle(texture)) return std::nullopt;
            input.Texture = ResolveHandle(owner, texture);
            if (!input.Texture || texture == destination ||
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

const lc_texture* DataDrivenBlitPass::Destination() const noexcept { return _destination; }

bool DataDrivenBlitPass::Samples(const lc_texture* texture) const noexcept {
    return std::ranges::any_of(_inputs, [texture](const Input& i) { return i.Texture == texture; });
}

void DataDrivenBlitPass::AddPass(radray::RDGBuilder& graph, FrameTextureImports& imports, SrpShaderLibrary& library) const {
    const auto* material = _material ? library.Find(_material, _mode, _mask) : library.Find(_shader, _mode, _mask);
    if (!material) return;
    auto variant = material->FindVariant(_variant);
    if (!variant) return;
    if (material->RenderState != "{}") return;
    const auto* cached = library.Fullscreen(*material, *variant, _destination->Desc.Format);
    if (!cached) {
        RADRAY_ERR_LOG("Unsupported fullscreen pass interface for {} / {}", _shader, _mode);
        return;
    }
    auto bindings = FrameArray<BlitBinding>(*_memory, cached->Bindings.size());
    auto sources = FrameArray<const Input*>(*_memory, bindings.size());
    size_t used = 0;
    for (const auto& input : _inputs) {
        const auto it = cached->Bindings.find(input.Name);
        if (it == cached->Bindings.end()) continue;
        const auto* loc = &it->second;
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
            bindings[i].Constants = FrameConstantBuffer(graph, input.Constants, radray::DynamicBufferResidency::PreferDevice, cached->UniformAlignment);
        }
    }
    SortBindings(bindings);
    auto dst = imports.Import(_destination);
    auto pass = graph.AddRasterPass(_shader.empty() ? _mode : _shader, BlitData{cached, _destination->Desc.Width, _destination->Desc.Height, bindings, FrameArray<BlitGroup>(*_memory, used)}, RecordBlit, PrepareBlit);
    DeclareReads(pass, bindings);
    pass.WriteColor(0, dst, radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store);
    if (_destination->Texture) graph.MarkOutput(dst);
}

}  // namespace luciora
