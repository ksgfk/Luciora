#include <raynium/frame_blackboard.h>

#include <algorithm>
#include <charconv>
#include <raynium/immediate_pass.h>

namespace raynium {
namespace {
constexpr radray::array<std::string_view, 9> AttachmentNames{
    "raynium:depth_bounds", "raynium:depth_bounds_culled", "raynium:transmittance/0", "raynium:transmittance/1",
    "raynium:accumulation", "raynium:cloud_depth", "raynium:terrain_water_patch_depth", "raynium:always_on_top_depth", "raynium:entity_outline"};
}
FrameBlackboard::FrameBlackboard(radray::RDGBuilder& graph, FrameTextureImports& imports, const RasterPassPlan& targets, const Attachments* attachments)
    : _graph(graph), _imports(imports), _targets(targets), _attachments(attachments), _images(imports.Scratch()) {}

FrameImage FrameBlackboard::Read(std::string_view name) {
    RasterPassPlan::TargetView view;
    constexpr std::string_view colors = "raynium:color/";
    if (name == "raynium:depth") view = _targets.Depth();
    else if (name.starts_with(colors)) {
        auto index = name.substr(colors.size());
        uint32_t slot{};
        auto [end, error] = std::from_chars(index.data(), index.data() + index.size(), slot);
        if (error != std::errc{} || end != index.data() + index.size() || (index.size() > 1 && index.front() == '0')) return {};
        view = _targets.Color(slot);
    } else if (auto alias = std::ranges::find(AttachmentNames, name); alias != AttachmentNames.end()) {
        if (_attachments) view.Texture = (*_attachments)[alias - AttachmentNames.begin()];
    } else {
        auto found = std::ranges::find(_images, name, &NamedImage::Name);
        return found == _images.end() ? FrameImage{} : found->Image;
    }
    if (!view.Texture) return {};
    const auto& desc = view.Texture->Desc;
    return {_imports.Import(view.Texture), desc.Format, std::max(1u, desc.Width >> view.Mip), std::max(1u, desc.Height >> view.Mip),
            view.Mip, view.Layer, bool(view.Texture->Texture)};
}

FrameImage FrameBlackboard::Temporary(FrameImage reference, bool storage) {
    if (!reference.Handle.IsValid() || radray::gpu::IsDepthStencilFormat(reference.Format)) return {};
    using Use = radray::gpu::TextureUse;
    auto usage = Use::Resource | Use::RenderTarget | Use::CopySource | Use::CopyDestination;
    if (storage) usage |= Use::UnorderedAccess;
    auto handle = _graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = reference.Width, .Height = reference.Height,
        .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = reference.Format, .Usage = usage});
    return {handle, reference.Format, reference.Width, reference.Height};
}

FrameImage FrameBlackboard::Output(std::string_view name, bool storage) {
    auto image = Read(name);
    if (!image.Handle.IsValid() && name != "raynium:depth" && !name.starts_with("raynium:color/") && std::ranges::find(AttachmentNames, name) == AttachmentNames.end()) {
        image = Temporary(Read("raynium:color/0"), storage);
        if (image.Handle.IsValid()) {
            _graph.AddClearColor(image.Handle, {});
            _images.push_back({name, image});
        }
    }
    return image;
}

FrameImage FrameBlackboard::Snapshot(FrameImage src) {
    // A D3D12 compute SRV remains static while its root table is bound, including subsequent graphics work.
    auto handle = _graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = src.Width, .Height = src.Height,
        .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = src.Format,
        .Usage = radray::gpu::TextureUse::Resource | radray::gpu::TextureUse::CopyDestination});
    FrameImage result{handle, src.Format, src.Width, src.Height};
    if (handle.IsValid()) CopyRegion(_graph, src.Handle, src.Region(), handle, result.Region());
    return result;
}
}  // namespace raynium
