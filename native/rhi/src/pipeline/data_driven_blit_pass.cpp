#include <luciora/pipeline/data_driven_blit_pass.h>

#include <algorithm>
#include <cstring>
#include <luciora/pipeline/kernel_pass.h>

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

}  // namespace

std::optional<DataDrivenBlitPass> DataDrivenBlitPass::Decode(std::span<const radray::byte> payload, luciora_gpu_renderer* owner,
                                                             std::pmr::memory_resource& memory, const SrpShaderLibrary* registrations) {
    DataDrivenBlitPass pass{};
    Reader reader(payload);
    luciora_gpu_texture* destination{};
    uint32_t textures{}, constants{};
    if (!reader.ReadHandle(destination) || !reader.Read(pass._mask) || !reader.Read(textures) || !reader.Read(constants)) return std::nullopt;
    if (registrations) {
        if (!reader.Read(pass._material) || !registrations->IsRegistered(pass._material)) return std::nullopt;
    } else if (!reader.Name(pass._shader))
        return std::nullopt;
    if (!reader.Name(pass._mode) || !reader.Name(pass._variant)) return std::nullopt;
    pass._destination = ResolveHandle(owner, destination);
    if (!pass._destination || !(destination->Flags & LUCIORA_GPU_TEXTURE_ATTACHMENT) || destination->Desc.ArrayLayers != 1) return std::nullopt;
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
            luciora_gpu_texture* texture{};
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

const luciora_gpu_texture* DataDrivenBlitPass::Destination() const noexcept { return _destination; }

bool DataDrivenBlitPass::Samples(const luciora_gpu_texture* texture) const noexcept {
    return std::ranges::any_of(_inputs, [texture](const Input& i) { return i.Texture == texture; });
}

void DataDrivenBlitPass::AddPass(radray::RDGBuilder& graph, FrameTextureImports& imports, SrpShaderLibrary& library) const {
    const auto* material = _material ? library.Find(_material, _mode, _mask) : library.Find(_shader, _mode, _mask);
    if (!material) return;
    auto variant = material->FindVariant(_variant);
    if (!variant) return;
    auto bindings = FrameArray<KernelPass::Binding>(*_memory, _inputs.size());
    size_t used = 0;
    for (const auto& input : _inputs) {
        const auto loc = material->Shader.Get()->FindBinding(input.Name);
        if (!loc) continue;
        using radray::gpu::BindingKind;
        if (loc->Count != 1 || loc->Kind != (input.Texture ? BindingKind::Texture : BindingKind::CBuffer) ||
            (!input.Texture && input.Constants.size() < loc->BufferByteSize)) {
            RADRAY_ERR_LOG("Incompatible fullscreen binding {} in {}", input.Name, _shader);
            return;
        }
        auto& binding = bindings[used++];
        binding.Name = input.Name;
        if (input.Texture) {
            binding.Texture = imports.Import(input.Texture);
            binding.View = {.Dim = radray::gpu::TextureDimension::Dim2D, .Range = {0, 1, 0, 1, radray::gpu::TextureAspect::Color}};
        } else {
            binding.Buffer = FrameConstantBuffer(graph, input.Constants);
        }
    }
    auto kernel = KernelPass::Create(library, *material, *variant, bindings.first(used));
    if (!kernel) return;
    const auto dst = imports.Import(_destination);
    const KernelPass::Target target{dst};
    const radray::Rect area{0, 0, _destination->Desc.Width, _destination->Desc.Height};
    if (!std::move(*kernel).AddFullscreenRaster(graph, _shader.empty() ? _mode : _shader, area, {&target, 1})) {
        RADRAY_ERR_LOG("Unsupported fullscreen pass interface for {} / {}", _shader, _mode);
        return;
    }
    if (_destination->Texture) graph.MarkOutput(dst);
}

}  // namespace luciora
