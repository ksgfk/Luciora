#include "pipeline/immediate_pass.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <radray/logger.h>
#include "pipeline/pass_layout.h"
#include "pipeline/raster_records.h"

namespace luciora {
RasterPassPlan* RasterPassPlan::Decode(
    std::pmr::memory_resource& memory,
    std::span<const radray::byte> record,
    luciora_gpu_renderer* owner,
    uint32_t maxColors, std::string_view name) {
    wire::Pass header{};
    if (!wire::ReadRasterHeader(record, header) || header.Colors > maxColors) return nullptr;
    radray::InlineVector<Target, 9> attachments;
    for (uint32_t i = 0; i < header.Colors + header.Depth; ++i) {
        wire::Attachment attachment{};
        std::memcpy(&attachment, record.data() + sizeof(header) + i * sizeof(attachment), sizeof(attachment));
        attachments.push_back({attachment.View, attachment.Clear, attachment.Value});
    }
    return Create(memory, owner, header.Area, {attachments.data(), header.Colors},
                  header.Depth ? &attachments.back() : nullptr, name);
}

RasterPassPlan* RasterPassPlan::DecodeClaimed(
    std::pmr::memory_resource& memory,
    std::span<const radray::byte> record,
    luciora_gpu_renderer* owner,
    uint32_t maxColors, std::string_view name,
    std::span<const radray::gpu::TextureFormat> drawFormats) {
    wire::Pass header{};
    if (!wire::ReadRasterHeader(record, header) || header.Colors != 1 || header.Depth != 1 ||
        drawFormats.size() > maxColors) return nullptr;
    wire::Attachment color{};
    wire::Attachment depth{};
    std::memcpy(&color, record.data() + sizeof(header), sizeof(color));
    std::memcpy(&depth, record.data() + sizeof(header) + sizeof(color), sizeof(depth));
    if (color.Clear > 1 || color.View.Mip || color.View.Layer || depth.View.Mip || depth.View.Layer) return nullptr;
    if (color.Clear) {
        for (uint32_t i = 0; i < 3; ++i) {
            auto& v = color.Value.Value[i];
            v = v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
        }
    }
    const Target colorTarget{color.View, color.Clear, color.Value};
    const Target depthTarget{depth.View, depth.Clear, depth.Value};
    auto* result = Create(memory, owner, header.Area, {&colorTarget, 1}, &depthTarget, name);
    if (!result) return nullptr;
    auto formats = FrameArray<radray::gpu::TextureFormat>(memory, drawFormats.size());
    std::copy(drawFormats.begin(), drawFormats.end(), formats.begin());
    result->_targets.Formats = formats;
    result->_claimed = true;
    return result;
}

void RasterPassPlan::SetClaimed(bool claimed) noexcept { _claimed = claimed; }
bool RasterPassPlan::IsClaimed() const noexcept { return _claimed; }
bool RasterPassPlan::HasColorClear() const noexcept { return !_colors.empty() && _colors[0].Clear; }
radray::gpu::ColorClearValue RasterPassPlan::ColorClearValue() const noexcept { return _colors.empty() ? radray::gpu::ColorClearValue{} : _colors[0].Value; }
bool RasterPassPlan::HasDepthClear() const noexcept { return _depth.Clear; }
float RasterPassPlan::DepthClearValue() const noexcept { return _depth.Value.Value[0]; }
bool RasterPassPlan::HasDepth() const noexcept { return _depth.Texture != nullptr || _depth.Local != nullptr; }
const luciora_gpu_texture* RasterPassPlan::DepthTexture() const noexcept { return _depth.Texture; }
const RasterPassTargets& RasterPassPlan::Targets() const noexcept { return _targets; }

RasterPassPlan* RasterPassPlan::Create(
    std::pmr::memory_resource& memory, luciora_gpu_renderer* owner, radray::Rect area,
    std::span<const Target> colors, const Target* depth, std::string_view name) {
    auto* result = FrameArray<RasterPassPlan>(memory, 1).data();
    result->_name = name;
    result->_area = area;
    result->_colors = FrameArray<Attachment>(memory, colors.size());
    auto formats = FrameArray<radray::gpu::TextureFormat>(memory, colors.size());

    const auto bind = [&](const Target& input, Attachment& output, bool isDepth) {
        const auto& view = input.View;
        auto* texture = ResolveHandle(owner, view.Texture);
        if (!texture || !(texture->Flags & LUCIORA_GPU_TEXTURE_ATTACHMENT) ||
            input.Clear > 1 || view.Mip >= texture->Desc.MipLevels || view.Layer >= texture->Desc.ArrayLayers ||
            isDepth != radray::gpu::IsDepthStencilFormat(texture->Desc.Format) ||
            (isDepth && input.Clear && !(input.Value.Value[0] >= 0 && input.Value.Value[0] <= 1))) return false;
        for (const auto& previous : result->_colors)
            if (previous.Texture == texture) return false;
        const uint32_t width = std::max(1u, texture->Desc.Width >> view.Mip);
        const uint32_t height = std::max(1u, texture->Desc.Height >> view.Mip);
        if (result->_width && (result->_width != width || result->_height != height)) return false;
        result->_width = width;
        result->_height = height;
        output = {texture, {}, view.Mip, view.Layer, input.Clear != 0, input.Value};
        return true;
    };

    for (size_t i = 0; i < colors.size(); ++i) {
        const auto& color = colors[i];
        if (color.Local) {
            const auto& desc = color.Local->Descriptor;
            if (color.View.Texture || (result->_width && (result->_width != desc.Width || result->_height != desc.Height))) return nullptr;
            result->_width = desc.Width;
            result->_height = desc.Height;
            result->_colors[i] = {nullptr, {}, 0, 0, color.Clear != 0, color.Value, color.Local};
            formats[i] = desc.Format;
        } else {
            if (color.View.Texture && !bind(color, result->_colors[i], false)) return nullptr;
            const auto* texture = result->_colors[i].Texture;
            formats[i] = texture ? texture->Desc.Format : radray::gpu::TextureFormat::UNKNOWN;
        }
    }
    if (depth && depth->Local) {
        const auto& desc = depth->Local->Descriptor;
        if (depth->View.Texture || !radray::gpu::IsDepthStencilFormat(desc.Format) ||
            (result->_width && (result->_width != desc.Width || result->_height != desc.Height))) return nullptr;
        result->_width = desc.Width;
        result->_height = desc.Height;
        result->_depth = {nullptr, {}, 0, 0, depth->Clear != 0, depth->Value, depth->Local};
    } else if (depth && !bind(*depth, result->_depth, true))
        return nullptr;
    if (area.X < 0 || area.Y < 0 || !area.Width || !area.Height ||
        uint64_t(area.X) + area.Width > result->_width || uint64_t(area.Y) + area.Height > result->_height) return nullptr;
    result->_targets = {formats, result->_width, result->_height};
    return result;
}

bool RasterPassPlan::TryFoldClear(
    const luciora_gpu_texture* texture,
    uint32_t mip,
    uint32_t layer,
    const radray::gpu::ColorClearValue& value) noexcept {
    if (_area.X || _area.Y || _area.Width != _width || _area.Height != _height) return false;
    const auto fold = [&](Attachment& a) {
        if (a.Texture != texture || a.Mip != mip || a.Layer != layer || a.Clear) return false;
        a.Clear = true;
        a.Value = value;
        return true;
    };
    if (radray::gpu::IsDepthStencilFormat(texture->Desc.Format)) {
        return !(radray::gpu::GetTextureFormatAspects(texture->Desc.Format) & radray::gpu::TextureAspect::Stencil) &&
               fold(_depth);
    }
    for (auto& color : _colors) {
        if (fold(color)) return true;
    }
    return false;
}

bool RasterPassPlan::AddDraw(
    std::pmr::memory_resource& memory,
    std::pmr::vector<RasterOp>& ops,
    std::span<const radray::byte> bytes,
    luciora_gpu_renderer* owner,
    const StaticGeometryRegistry& geometry,
    uint64_t instanceBytes, uint32_t capabilities) {
    auto* draw = FrameArray<ImmediateDraw>(memory, 1).data();
    if (!draw->Decode(memory, bytes, owner, _targets, _area, geometry, instanceBytes, capabilities)) return false;
    ops.emplace_back(draw);
    return true;
}

RasterPassPlan* RasterPassPlan::ContinueDomain(std::pmr::memory_resource& memory, uint32_t domain, bool terrain) const {
    if (!_domainMask || (!terrain && !_terrain && (_domainMask & (1u << domain))) || _targets.Stage || _containsTimestamp) return nullptr;
    auto* next = FrameArray<RasterPassPlan>(memory, 1).data();
    next->_name = _name;
    next->_area = _area;
    next->_width = _width;
    next->_height = _height;
    next->_targets = _targets;
    next->_colors = FrameArray<Attachment>(memory, _colors.size());
    std::copy(_colors.begin(), _colors.end(), next->_colors.begin());
    for (auto& a : next->_colors) a.Clear = false;
    next->_depth = _depth;
    next->_depth.Clear = false;
    next->_claimed = _claimed;
    return next;
}

radray::Rect RasterPassPlan::Area() const noexcept { return _area; }

void RasterPassPlan::Domain(uint32_t domain) {
    constexpr std::string_view kDomainNames[] = {"World.Lit", "World.VFX", "World.UI", "ViewModel.Raster", "Screen.GUI"};
    if (domain >= std::size(kDomainNames)) return;
    _domainMask |= 1u << domain;
    _name = _domainMask == (1u << domain) ? kDomainNames[domain] : "World.Mixed";
}

bool RasterPassPlan::AddManaged(std::pmr::memory_resource& memory, std::pmr::vector<RasterOp>& ops, WorldRenderer& world, const WorldDraw& mark, std::span<const radray::byte> bytes, luciora_gpu_renderer* owner) {
    ManagedTerrain* pass = nullptr;
    if (!world.Terrain(memory, mark, bytes, owner, _targets, _area, pass)) return false;
    if (pass) ops.emplace_back(pass);
    _terrain = true;
    const auto layer = mark.Layer & 3u;
    _name = layer == 1 ? "World.Solid" : layer == 2 ? "World.Cutout"
                                                    : "World.Translucent";
    return true;
}

void RasterPassPlan::WriteTimestamp(std::pmr::vector<RasterOp>& ops, uint32_t physicalIndex) {
    ops.emplace_back(physicalIndex);
    _containsTimestamp = true;
}

void RasterPassPlan::Finish(std::pmr::memory_resource& memory, const std::pmr::vector<RasterOp>& ops) {
    _commands = FreezeFrameArray(memory, ops);
    if (!_claimed && ops.size() > 1) {
        ImmediateDraw* table[64]{};
        for (const auto& command : _commands)
            if (auto* draw = command.Get<ImmediateDraw>()) draw->ReuseBindings(table);
    }
}

void RasterPassPlan::Measure(luciora_gpu_frame_metrics& metrics) const {
    for (const auto& command : _commands) {
        if (auto* draw = command.Get<ImmediateDraw>()) {
            draw->MeasureInstances(metrics);
            ++metrics.scene_calls;
            metrics.bind_calls += draw->BindingCount();
        } else if (auto* terrain = command.Get<ManagedTerrain>()) {
            terrain->Measure(metrics);
        }
    }
}

void RasterPassPlan::ImportResources(radray::RDGBuilder& graph, FrameTextureImports& imports, radray::RDGBufferHandle instanceBuffer) {
    for (auto& command : _commands) {
        if (auto* draw = command.Get<ImmediateDraw>())
            draw->Import(graph, imports, instanceBuffer);
        else if (auto* terrain = command.Get<ManagedTerrain>())
            terrain->Import(graph, imports);
    }
}

bool RasterPassPlan::Record(const StageData& data, radray::RDGRasterPassContext& context) noexcept {
    auto& encoder = context.GetEncoder();
    encoder.SetViewport({0, 0, float(data.Pass->_width), float(data.Pass->_height), 0, 1});
    encoder.SetScissor(data.Pass->_area);
    ImmediatePassStateCache stateCache{};
    stateCache.SeedScissor(data.Pass->_area);
    for (const auto& command : data.Pass->_commands) {
        if (auto* viewport = command.Get<radray::Rect>()) {
            encoder.SetViewport({float(viewport->X), float(viewport->Y), float(viewport->Width ? viewport->Width : data.Pass->_width),
                                 float(viewport->Height ? viewport->Height : data.Pass->_height), 0, 1});
        } else if (auto idx = command.Get<uint32_t>()) {
            data.Queries->WriteInline(*encoder.GetCommandBuffer(), *idx);
        } else if (auto* draw = command.Get<ImmediateDraw>()) {
            if (!draw->Record(encoder, stateCache)) return false;
        } else if (auto* terrain = command.Get<ManagedTerrain>()) {
            const auto scissor = terrain->Scissor();
            encoder.SetScissor(scissor);
            if (!terrain->Record(encoder)) return false;
            stateCache.Invalidate();
            stateCache.SeedScissor(scissor);
        }
    }
    return encoder.IsValid();
}

bool RasterPassPlan::Prepare(StageData& data, radray::RDGPrepareContext& ctx) noexcept {
    const auto& depthTex = data.Pass->_depth.Texture;
    const auto format = data.Pass->_depth.Local ? data.Pass->_depth.Local->Descriptor.Format : depthTex ? depthTex->Desc.Format
                                                                                                        : radray::gpu::TextureFormat::UNKNOWN;
    for (auto& cmd : data.Pass->_commands) {
        if (auto* draw = cmd.Get<ImmediateDraw>(); draw && !draw->Prepare(ctx, format)) {
            RADRAY_ERR_LOG("{}: failed to prepare dynamic draw", data.Pass->_name);
            return false;
        }
        if (auto* managed = cmd.Get<ManagedTerrain>(); managed && !managed->Prepare(ctx, format)) {
            RADRAY_ERR_LOG("Unable to prepare managed terrain");
            return false;
        }
    }
    return true;
}

template <class Builder>
void RasterPassPlan::Declare(Builder& pass) {
    for (auto& command : _commands) {
        if (auto* draw = command.Get<ImmediateDraw>())
            draw->Declare(pass);
        else if (auto* terrain = command.Get<ManagedTerrain>())
            terrain->Declare(pass);
    }
}

void RasterPassPlan::Replay(
    radray::RDGBuilder& graph,
    FrameTextureImports& imports,
    const FrameTimestamps& timestamps,
    radray::RDGBufferHandle instanceBuffer) {
    if (_commands.empty() && !_depth.Clear && std::ranges::none_of(_colors, &Attachment::Clear)) return;
    const bool full = _area.Width == _width && _area.Height == _height;
    // Initialization passes have to precede the raster node in the graph.
    for (size_t i = 0; i < _colors.size(); ++i) {
        auto& color = _colors[i];
        if (color.Local)
            color.Handle = color.Local->Handle;
        else if (color.Texture) {
            imports.NotifyTextureMutated(color.Texture->Texture.Get());
            color.Handle = imports.Import(color.Texture, color.Clear && full);
        }
    }
    radray::RDGTextureHandle depth;
    if (_depth.Local)
        depth = _depth.Local->Handle;
    else if (_depth.Texture) {
        imports.NotifyTextureMutated(_depth.Texture->Texture.Get());
        depth = imports.Import(
            _depth.Texture,
            _depth.Clear && full &&
                !(radray::gpu::GetTextureFormatAspects(_depth.Texture->Desc.Format) & radray::gpu::TextureAspect::Stencil));
    }
    ImportResources(graph, imports, instanceBuffer);
    auto pass = graph.AddRasterPass(_name, StageData{this, &timestamps}, Record, Prepare);
    Declare(pass);
    pass.SetRenderArea(_area);
    for (uint32_t i = 0; i < _colors.size(); ++i) {
        if (_colors[i].Handle.IsValid()) {
            const auto& a = _colors[i];
            pass.WriteColor(
                i,
                _colors[i].Handle,
                a.Clear ? radray::gpu::LoadAction::Clear : radray::gpu::LoadAction::Load,
                radray::gpu::StoreAction::Store,
                a.Value,
                radray::RDGAttachmentSlice{a.Mip, a.Layer, 1});
            if (a.Texture && a.Texture->Texture) graph.MarkOutput(a.Handle);
        }
    }
    if (depth.IsValid()) {
        const auto& a = _depth;
        const auto aspects = radray::gpu::GetTextureFormatAspects(a.Local ? a.Local->Descriptor.Format : a.Texture->Desc.Format);
        pass.SetDepthStencil(
            depth,
            radray::gpu::TextureSyncState::DepthStencilWrite(),
            a.Clear ? radray::gpu::LoadAction::Clear : radray::gpu::LoadAction::Load,
            radray::gpu::StoreAction::Store,
            aspects & radray::gpu::TextureAspect::Stencil ? radray::gpu::LoadAction::Load : radray::gpu::LoadAction::DontCare,
            aspects & radray::gpu::TextureAspect::Stencil ? radray::gpu::StoreAction::Store : radray::gpu::StoreAction::Discard,
            {a.Value.Value[0], 0},
            radray::RDGAttachmentSlice{a.Mip, a.Layer, 1});
        if (a.Texture && a.Texture->Texture) graph.MarkOutput(depth);
    }
    if (_containsTimestamp) {
        pass.NeverCull();
        graph.AddOrderBarrier(pass.GetHandle());
    }
}

bool RasterPassPlan::WritesColor(const luciora_gpu_texture* texture) const noexcept {
    return std::ranges::any_of(_colors, [texture](const Attachment& color) { return color.Texture == texture; });
}

bool RasterPassPlan::WritesAnyTextureOf(const ImmediateDraw& draw) const noexcept {
    for (const auto& color : _colors) {
        if (color.Texture && draw.ReadsTexture(color.Texture)) return true;
    }
    return _depth.Texture && draw.ReadsTexture(_depth.Texture);
}

bool TiledRasterPlan::WritesColor(const luciora_gpu_texture* texture) const noexcept {
    return std::ranges::any_of(Stages, [texture](const auto* stage) { return stage->WritesColor(texture); });
}

bool TiledRasterPlan::WritesAnyTextureOf(const ImmediateDraw& draw) const noexcept {
    for (const auto& attachment : _attachments) {
        if (attachment.Texture && draw.ReadsTexture(attachment.Texture)) return true;
    }
    return false;
}

TiledRasterPlan* TiledRasterPlan::Decode(radray::FrameSlot& slot, std::pmr::memory_resource& memory,
                                         std::span<const radray::byte> record, luciora_gpu_renderer* owner, uint32_t maxColors,
                                         bool supportsMemorylessAttachments, std::string_view name, bool managed) {
    struct Header {
        uint32_t Opcode, Size;
        luciora_gpu_pass_layout* Layout;
        radray::Rect Area;
    } header{};
    static_assert(sizeof(Header) == 32);
    if (record.size() < sizeof(header)) return nullptr;
    std::memcpy(&header, record.data(), sizeof(header));
    if (!ResolveHandle(owner, header.Layout)) return nullptr;
    const auto& topology = header.Layout->Impl->Compatible()->GetDescription();
    if (record.size() != sizeof(header) + topology.Attachments.size() * sizeof(wire::Attachment) ||
        std::ranges::any_of(topology.Stages, [&](const auto& stage) { return stage.Colors.size() > maxColors; })) return nullptr;
    radray::InlineVector<RasterPassPlan::Target, 8> targets;
    uint64_t clears = 0, discards = 0, dontLoad = 0;
    for (size_t i = 0; i < topology.Attachments.size(); ++i) {
        wire::Attachment a{};
        std::memcpy(&a, record.data() + sizeof(header) + sizeof(a) * i, sizeof(a));
        if (a.Flags > 3 || a.Clear > 1 || !a.View.Texture) return nullptr;
        discards |= uint64_t(a.Flags & 1u) << i;
        dontLoad |= uint64_t(a.Flags >> 1) << i;
        clears |= uint64_t(a.Clear) << i;
        targets.push_back({a.View, a.Clear, a.Value});
    }
    // A RenderPearl discard on entry does not prove fullscreen coverage to RDG.
    // Define those pixels before any later subpass can consume the attachment.
    for (const auto& stage : topology.Stages) {
        for (const auto& input : stage.Inputs) {
            if (input.Attachment == UINT32_MAX) continue;
            const auto bit = uint64_t{1} << input.Attachment;
            if (dontLoad & bit) {
                clears |= bit;
                dontLoad &= ~bit;
                targets[input.Attachment].Clear = true;
            }
        }
    }
    auto layout = header.Layout->Impl->Execution(clears, discards, dontLoad);
    if (managed && topology.Stages.size() == 5 && layout) {
        // Only attachment-local scratch may be replaced. Loaded or exported textures
        // are shared with the surrounding tape and keep their original identities.
        for (size_t i = 0; i < targets.size(); ++i) {
            const auto& attachment = layout->GetDescription().Attachments[i];
            auto& target = targets[i];
            if (attachment.Load == radray::gpu::LoadAction::Load || attachment.Store != radray::gpu::StoreAction::Discard) continue;
            auto* texture = ResolveHandle(owner, target.View.Texture);
            if (!texture || target.View.Mip || target.View.Layer || attachment.Format != texture->Desc.Format) return nullptr;
            auto* local = FrameArray<RasterPassPlan::LocalColor>(memory, 1).data();
            using radray::gpu::TextureUse;
            const bool depth = radray::gpu::IsDepthStencilFormat(attachment.Format);
            auto usage = depth ? TextureUse::DepthStencilRead | TextureUse::DepthStencilWrite : radray::gpu::TextureUses{TextureUse::RenderTarget};
            usage |= TextureUse::PixelLocal;
            const bool memoryless = layout->IsNativeTiled() && supportsMemorylessAttachments;
            local->Descriptor = {.Dim = radray::gpu::TextureDimension::Dim2D, .Width = texture->Desc.Width, .Height = texture->Desc.Height, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = attachment.Format, .Usage = usage, .Hints = memoryless ? radray::gpu::ResourceHint::Memoryless : radray::gpu::ResourceHint::None};
            target.Local = local;
            target.View = {};
        }
        name = "World.OIT";
    }
    return Create(slot, memory, owner, header.Area, layout, targets, name);
}

TiledRasterPlan* TiledRasterPlan::Create(radray::FrameSlot& slot, std::pmr::memory_resource& memory, luciora_gpu_renderer* owner, radray::Rect area,
                                         const radray::shared_ptr<const radray::gpu::TiledPassLayout>& layout,
                                         std::span<const RasterPassPlan::Target> attachments, std::string_view name) {
    if (!layout) return nullptr;
    const auto& topology = layout->GetDescription();
    if (attachments.size() != topology.Attachments.size()) return nullptr;
    auto* result = FrameArray<TiledRasterPlan>(memory, 1).data();
    result->_name = name;
    result->_attachments = FrameArray<RasterPassPlan::Attachment>(memory, attachments.size());
    result->Stages = FrameArray<RasterPassPlan*>(memory, topology.Stages.size());
    uint32_t width = 0, height = 0;
    for (size_t i = 0; i < attachments.size(); ++i) {
        const auto& a = attachments[i];
        auto* texture = ResolveHandle(owner, a.View.Texture);
        const auto& desc = topology.Attachments[i];
        if (a.Local) {
            if (a.View.Texture || a.Local->Descriptor.Format != desc.Format || a.View.Mip || a.View.Layer) return nullptr;
        } else {
            if (!texture || !(texture->Flags & LUCIORA_GPU_TEXTURE_ATTACHMENT) || texture->Desc.Format != desc.Format ||
                a.View.Mip >= texture->Desc.MipLevels || a.View.Layer >= texture->Desc.ArrayLayers || desc.Samples != 1) return nullptr;
            for (size_t j = 0; j < i; ++j)
                if (result->_attachments[j].Texture == texture) return nullptr;
        }
        const auto w = a.Local ? a.Local->Descriptor.Width : std::max(1u, texture->Desc.Width >> a.View.Mip);
        const auto h = a.Local ? a.Local->Descriptor.Height : std::max(1u, texture->Desc.Height >> a.View.Mip);
        if (i && (w != width || h != height)) return nullptr;
        width = w;
        height = h;
        result->_attachments[i] = {texture, {}, a.View.Mip, a.View.Layer, desc.Load == radray::gpu::LoadAction::Clear, a.Value, a.Local};
    }
    for (uint32_t i = 0; i < topology.Stages.size(); ++i) {
        const auto& stage = topology.Stages[i];
        radray::InlineVector<RasterPassPlan::Target, 8> colors;
        for (const auto& ref : stage.Colors)
            colors.push_back(ref.Attachment == UINT32_MAX ? RasterPassPlan::Target{} : attachments[ref.Attachment]);
        auto* depth = stage.DepthStencil.Attachment == UINT32_MAX ? nullptr : &attachments[stage.DepthStencil.Attachment];
        auto* pass = RasterPassPlan::Create(memory, owner, area, colors, depth, "RenderPearl.Subpass");
        if (!pass) return nullptr;
        pass->_targets.Stage = slot.Emplace<radray::gpu::TiledStageTarget>(layout, i);
        result->Stages[i] = pass;
    }
    return result;
}

void TiledRasterPlan::Replay(radray::RDGBuilder& graph, FrameTextureImports& imports, const FrameTimestamps& timestamps,
                             radray::RDGBufferHandle instanceBuffer) {
    const auto& first = *Stages.front();
    const auto& layout = first._targets.Stage->Layout;
    const bool full = first._area.Width == first._width && first._area.Height == first._height;
    for (auto& a : _attachments) {
        if (a.Local && !a.Local->Handle.IsValid()) a.Local->Handle = graph.CreateTexture(a.Local->Descriptor);
        if (!a.Local && a.Texture) imports.NotifyTextureMutated(a.Texture->Texture.Get());
        a.Handle = a.Local ? a.Local->Handle : imports.Import(a.Texture, a.Clear && full);
    }
    bool timed = false;
    for (auto* stage : Stages) {
        stage->ImportResources(graph, imports, instanceBuffer);
        timed |= stage->_containsTimestamp;
    }
    auto handle = graph.AddTiledPass(_name, layout, [&](radray::RDGTiledPassBuilder& group) {
        group.SetExtent(first._width, first._height).SetRenderArea(first._area);
        for (uint32_t i = 0; i < _attachments.size(); ++i) {
            const auto& a = _attachments[i];
            radray::gpu::ClearValue value = a.Value;
            if (radray::gpu::IsDepthStencilFormat(layout->GetDescription().Attachments[i].Format))
                value = radray::gpu::DepthStencilClearValue{a.Value.Value[0], 0};
            group.BindAttachment(i, a.Handle, {a.Mip, a.Layer, 1}, value);
        }
        for (auto* stage : Stages) {
            group.AddStage(stage->_name, RasterPassPlan::StageData{stage, &timestamps}, [&](radray::RDGTiledStageBuilder& builder, RasterPassPlan::StageData&) { stage->Declare(builder); }, RasterPassPlan::Record, RasterPassPlan::Prepare);
        }
        if (timed) group.NeverCull();
    });
    if (timed) graph.AddOrderBarrier(handle);
    for (size_t i = 0; i < _attachments.size(); ++i) {
        const auto& a = _attachments[i];
        if (a.Texture && a.Texture->Texture && layout->GetDescription().Attachments[i].Store == radray::gpu::StoreAction::Store)
            graph.MarkOutput(a.Handle);
    }
}
}  // namespace luciora
