#include <radray/logger.h>
#include <luciora/pipeline/immediate_pass.h>
#include <luciora/pipeline/kernel_pass.h>

#include <algorithm>
#include <cstring>
#include <cmath>

#include <luciora/pipeline/raster_records.h>
#include <luciora/pipeline/pass_layout.h>

namespace luciora {
RasterPassPlan* RasterPassPlan::Decode(
    std::pmr::memory_resource& memory,
    std::span<const radray::byte> record,
    luciora_gpu_renderer* owner,
    uint32_t maxColors, bool world, std::string_view name, LocalColor* canvas) {
    struct Wire {
        luciora_gpu_texture* Id;
        uint32_t Mip;
        uint32_t Layer;
        uint32_t Clear;
        uint32_t Reserved;
        radray::gpu::ColorClearValue Value;
    };
    static_assert(sizeof(Wire) == 40);
    wire::Pass header{};
    if (!wire::ReadRasterHeader(record, header) || header.Colors > maxColors) return nullptr;
    radray::InlineVector<Target, 9> attachments;
    for (uint32_t i = 0; i < header.Colors + header.Depth; ++i) {
        Wire wire{};
        std::memcpy(&wire, record.data() + sizeof(header) + i * sizeof(Wire), sizeof(wire));
        attachments.push_back({{wire.Id, wire.Mip, wire.Layer}, wire.Clear, wire.Value});
    }
    if (canvas) {
        if (header.Colors != 1 || header.Depth != 1 || maxColors < 2 || attachments[0].Clear > 1 ||
            attachments[0].View.mip || attachments[0].View.layer || attachments[1].View.mip || attachments[1].View.layer) return nullptr;
        auto value = attachments[0].Value;
        if (attachments[0].Clear) {
            for (uint32_t i = 0; i < 3; ++i) {
                auto& v = value.Value[i];
                v = v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
            }
        }
        const Target targets[] = {{.Clear = attachments[0].Clear, .Value = value, .Local = canvas},
                                  {.Clear = attachments[0].Clear, .Local = canvas + 1}};
        return Create(memory, owner, header.Area, targets, &attachments.back(), world, name);
    }
    auto* pass = Create(memory, owner, header.Area, {attachments.data(), header.Colors},
                        header.Depth ? &attachments.back() : nullptr, world, name);
    return pass;
}

RasterPassPlan* RasterPassPlan::Create(
    std::pmr::memory_resource& memory, luciora_gpu_renderer* owner, radray::Rect area,
    std::span<const Target> colors, const Target* depth, bool world, std::string_view name) {
    auto* result = FrameArray<RasterPassPlan>(memory, 1).data();
    result->_name = name;
    result->_area = area;
    result->_colors = FrameArray<Attachment>(memory, colors.size());
    auto formats = FrameArray<radray::gpu::TextureFormat>(memory, colors.size());

    const auto bind = [&](const Target& input, Attachment& output, bool isDepth) {
        const auto& view = input.View;
        auto* texture = ResolveHandle(owner, view.texture);
        if (!texture || !(texture->Flags & LUCIORA_GPU_TEXTURE_ATTACHMENT) ||
            input.Clear > 1 || view.mip >= texture->Desc.MipLevels || view.layer >= texture->Desc.ArrayLayers ||
            isDepth != radray::gpu::IsDepthStencilFormat(texture->Desc.Format) ||
            (isDepth && input.Clear && !(input.Value.Value[0] >= 0 && input.Value.Value[0] <= 1))) return false;
        for (const auto& previous : result->_colors)
            if (previous.Texture == texture) return false;
        const uint32_t width = std::max(1u, texture->Desc.Width >> view.mip);
        const uint32_t height = std::max(1u, texture->Desc.Height >> view.mip);
        if (result->_width && (result->_width != width || result->_height != height)) return false;
        result->_width = width;
        result->_height = height;
        output = {texture, {}, view.mip, view.layer, input.Clear != 0, input.Value};
        return true;
    };

    for (size_t i = 0; i < colors.size(); ++i) {
        const auto& color = colors[i];
        if (color.Local) {
            const auto& desc = color.Local->Descriptor;
            if (color.View.texture || (result->_width && (result->_width != desc.Width || result->_height != desc.Height))) return nullptr;
            result->_width = desc.Width;
            result->_height = desc.Height;
            result->_colors[i] = {nullptr, {}, 0, 0, color.Clear != 0, color.Value, color.Local};
            formats[i] = desc.Format;
        } else {
            if (color.View.texture && !bind(color, result->_colors[i], false)) return nullptr;
            const auto* texture = result->_colors[i].Texture;
            formats[i] = texture ? texture->Desc.Format : radray::gpu::TextureFormat::UNKNOWN;
        }
    }
    if (depth && depth->Local) {
        const auto& desc = depth->Local->Descriptor;
        if (depth->View.texture || !radray::gpu::IsDepthStencilFormat(desc.Format) ||
            (result->_width && (result->_width != desc.Width || result->_height != desc.Height))) return nullptr;
        result->_width = desc.Width;
        result->_height = desc.Height;
        result->_depth = {nullptr, {}, 0, 0, depth->Clear != 0, depth->Value, depth->Local};
    } else if (depth && !bind(*depth, result->_depth, true))
        return nullptr;
    if (area.X < 0 || area.Y < 0 || !area.Width || !area.Height ||
        uint64_t(area.X) + area.Width > result->_width || uint64_t(area.Y) + area.Height > result->_height) return nullptr;
    result->_targets = {formats, world, result->_width, result->_height};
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

bool RasterPassPlan::AddTerrain(
    std::pmr::memory_resource& memory, std::pmr::vector<RasterOp>& ops, const luciora_gpu_world_terrain& terrain,
    uint32_t stage, std::span<TerrainView> views, luciora_gpu_renderer* owner, ImmediatePipeline* selected, radray::RDGBufferHandle indirect) {
    auto* feature = FrameArray<TerrainFeature>(memory, 1).data();
    if (!feature->Decode(memory, terrain, stage, views, owner, _targets, _area, selected)) return false;
    feature->IndirectInput = indirect;
    AddTerrainFeature(*feature, ops);
    return true;
}

void RasterPassPlan::AddTerrainFeature(TerrainFeature& feature, std::pmr::vector<RasterOp>& ops) {
    ops.emplace_back(&feature);
}

bool RasterPassPlan::AddDraw(
    std::pmr::memory_resource& memory,
    std::pmr::vector<RasterOp>& ops,
    std::span<const radray::byte> bytes,
    luciora_gpu_renderer* owner, ImmediatePipeline* selected) {
    auto* draw = FrameArray<ImmediateDraw>(memory, 1).data();
    if (!draw->Decode(memory, bytes, owner, _targets, _area, selected)) return false;
    ops.emplace_back(draw);
    return true;
}

bool RasterPassPlan::AddDraw(
    std::pmr::memory_resource& memory, std::pmr::vector<RasterOp>& ops,
    const luciora_gpu_world_dynamic_draw& draw, luciora_gpu_renderer* owner, ImmediatePipeline* selected) {
    auto* command = FrameArray<ImmediateDraw>(memory, 1).data();
    if (!command->Decode(memory, draw, owner, _targets, _area, selected)) return false;
    ops.emplace_back(command);
    return true;
}

bool RasterPassPlan::AddInstancedGeometry(
    std::pmr::memory_resource& memory, std::pmr::vector<RasterOp>& ops, const luciora_gpu_world_instance_batch& batch, const InstancedGeometryFeature& geometry, luciora_gpu_renderer* owner, ImmediatePipeline* selected) {
    auto* feature = FrameArray<InstancedGeometryFeature>(memory, 1).data();
    *feature = geometry;
    if (!feature->Decode(memory, batch, owner, _targets, _area, selected)) return false;
    AddInstanceFeature(*feature, ops);
    return true;
}

void RasterPassPlan::AddInstanceFeature(InstancedGeometryFeature& decoded, std::pmr::vector<RasterOp>& ops) {
    auto* feature = &decoded;
    _needInstanceBuffer = true;
    _needGeometryIndirect |= feature->UsesIndirect();
    ops.emplace_back(feature);
}

RasterPassPlan* RasterPassPlan::ContinueDomain(std::pmr::memory_resource& memory, uint32_t domain) const {
    if (!_domainMask || (_domainMask & (1u << domain)) || _targets.Stage || _containsTimestamp) return nullptr;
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
    return next;
}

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
    _name = mark.Layer == 1 ? "World.Solid" : "World.Cutout";
    return true;
}

void RasterPassPlan::WriteTimestamp(std::pmr::vector<RasterOp>& ops, uint32_t physicalIndex) {
    ops.emplace_back(physicalIndex);
    _containsTimestamp = true;
}

void RasterPassPlan::Finish(std::pmr::memory_resource& memory, const std::pmr::vector<RasterOp>& ops) {
    _commands = FreezeFrameArray(memory, ops);
    if (ops.size() > 1) {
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
        } else if (auto* staticGeometry = command.Get<InstancedGeometryFeature>()) {
            metrics.scene_calls += staticGeometry->DrawCount();
            metrics.bind_calls += staticGeometry->BindingCount();
        } else if (auto* terrain = command.Get<ManagedTerrain>()) {
            terrain->Measure(metrics);
        } else if (auto* feature = command.Get<TerrainFeature>()) {
            const auto& view = *feature->View;
            const auto& layer = view.Draws->Layers[std::min(feature->Stage, uint32_t(Translucent))];
            metrics.terrain_records += layer.RecordCount;
            if (view.UseIndirect) {
                for (const auto& b : layer.Batches) {
                    metrics.terrain_calls += (uint64_t(b.ArgumentCount) + view.IndirectLimit - 1) / view.IndirectLimit;
                }
            } else {
                metrics.terrain_calls += layer.RecordCount;
            }
        }
    }
}

void RasterPassPlan::ImportResources(radray::RDGBuilder& graph, FrameTextureImports& imports,
                                     radray::RDGBufferHandle instanceBuffer, radray::RDGBufferHandle geometryIndirectBuffer) {
    for (auto& command : _commands) {
        if (auto* draw = command.Get<ImmediateDraw>())
            draw->Import(graph, imports, instanceBuffer);
        else if (auto* terrain = command.Get<TerrainFeature>())
            terrain->Import(graph, imports);
        else if (auto* managed = command.Get<ManagedTerrain>())
            managed->Import(graph, imports);
        else if (auto* staticGeometry = command.Get<InstancedGeometryFeature>()) {
            staticGeometry->Import(graph, imports, instanceBuffer, geometryIndirectBuffer);
        }
    }
}

bool RasterPassPlan::RecordAtlas(const StageData& data, radray::RDGRasterPassContext& context) noexcept {
    auto& encoder = context.GetEncoder();
    ImmediatePassStateCache state{};
    for (const auto& tile : data.Tiles) {
        const auto& area = tile.Area;
        encoder.SetViewport({float(area.X), float(area.Y), float(area.Width), float(area.Height), 0, 1});
        const auto push = std::as_bytes(std::span{tile.Constants});
        for (const auto& command : data.Pass->_commands) {
            if (const auto* draw = command.Get<ImmediateDraw>()) {
                if (!draw->Record(encoder, state, area, push)) return false;
            } else if (const auto* geometry = command.Get<InstancedGeometryFeature>()) {
                if (!geometry->Record(encoder, state, area, push)) return false;
            } else
                return false;
        }
    }
    return encoder.IsValid();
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
        } else if (auto* staticGeometry = command.Get<InstancedGeometryFeature>()) {
            if (!staticGeometry->Record(encoder, stateCache)) return false;
        } else if (auto* terrain = command.Get<ManagedTerrain>()) {
            encoder.SetScissor(data.Pass->_area);
            if (!terrain->Record(encoder)) return false;
            stateCache.Invalidate();
            stateCache.SeedScissor(data.Pass->_area);
        } else {
            if (!command.Get<TerrainFeature>()->Record(encoder)) return false;
            const auto scissor = command.Get<TerrainFeature>()->Scissor;
            encoder.SetScissor(scissor);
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
        if (auto* terrain = cmd.Get<TerrainFeature>(); terrain && !terrain->Prepare(ctx, format)) {
            RADRAY_ERR_LOG("{}: failed to prepare terrain stage {}", data.Pass->_name, static_cast<uint32_t>(terrain->Stage));
            return false;
        }
        if (auto* staticGeometry = cmd.Get<InstancedGeometryFeature>(); staticGeometry && !staticGeometry->Prepare(ctx, format)) {
            RADRAY_ERR_LOG("{}: failed to prepare instanced geometry", data.Pass->_name);
            return false;
        }
    }
    return true;
}

template <class Builder>
void RasterPassPlan::Declare(Builder& pass, radray::RDGBufferHandle instanceBuffer, radray::RDGBufferHandle geometryIndirectBuffer) {
    for (auto& command : _commands) {
        if (auto* draw = command.Get<ImmediateDraw>())
            draw->Declare(pass);
        else if (auto* terrain = command.Get<TerrainFeature>())
            terrain->Declare(pass);
        else if (auto* managed = command.Get<ManagedTerrain>())
            managed->Declare(pass);
        else if (auto* staticGeometry = command.Get<InstancedGeometryFeature>())
            staticGeometry->Declare(pass);
    }
    if (_needInstanceBuffer && instanceBuffer.IsValid()) pass.ReadBuffer(instanceBuffer, radray::gpu::BufferSyncState::Vertex());
    if (_needGeometryIndirect && geometryIndirectBuffer.IsValid()) pass.ReadBuffer(geometryIndirectBuffer, radray::gpu::BufferSyncState::Indirect());
}

void RasterPassPlan::Replay(
    radray::RDGBuilder& graph,
    FrameTextureImports& imports,
    const FrameTimestamps& timestamps,
    radray::RDGBufferHandle instanceBuffer,
    radray::RDGBufferHandle geometryIndirectBuffer,
    std::span<const AtlasTile> tiles) {
    if (_commands.empty() && !_depth.Clear && std::ranges::none_of(_colors, &Attachment::Clear)) return;
    const bool full = _area.Width == _width && _area.Height == _height;
    // Initialization passes have to precede the raster node in the graph.
    for (size_t i = 0; i < _colors.size(); ++i) {
        auto& color = _colors[i];
        if (color.Local)
            color.Handle = color.Local->Handle;
        else if (color.Texture)
            color.Handle = imports.Import(color.Texture, color.Clear && full);
    }
    radray::RDGTextureHandle depth;
    if (_depth.Local)
        depth = _depth.Local->Handle;
    else if (_depth.Texture) {
        depth = imports.Import(
            _depth.Texture,
            _depth.Clear && full &&
                !(radray::gpu::GetTextureFormatAspects(_depth.Texture->Desc.Format) & radray::gpu::TextureAspect::Stencil));
    }
    ImportResources(graph, imports, instanceBuffer, geometryIndirectBuffer);
    auto pass = graph.AddRasterPass(_name, StageData{this, &timestamps, tiles}, tiles.empty() ? Record : RecordAtlas, Prepare);
    Declare(pass, instanceBuffer, geometryIndirectBuffer);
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

RasterPassPlan::TargetView RasterPassPlan::Color(uint32_t slot) const noexcept {
    if (slot >= _colors.size()) return {};
    const auto& color = _colors[slot];
    return {color.Texture, color.Mip, color.Layer,
            color.Clear && color.Texture && !color.Mip && !color.Layer && color.Texture->Desc.MipLevels == 1 && color.Texture->Desc.ArrayLayers == 1 &&
                _area.Width == color.Texture->Desc.Width && _area.Height == color.Texture->Desc.Height};
}

RasterPassPlan::TargetView RasterPassPlan::Depth() const noexcept { return {_depth.Texture, _depth.Mip, _depth.Layer}; }

bool RasterPassPlan::WritesColor(const luciora_gpu_texture* texture) const noexcept {
    return std::ranges::any_of(_colors, [texture](const Attachment& color) { return color.Texture == texture; });
}

bool TiledRasterPlan::WritesColor(const luciora_gpu_texture* texture) const noexcept {
    return std::ranges::any_of(Stages, [texture](const auto* stage) { return stage->WritesColor(texture); });
}

TiledRasterPlan* TiledRasterPlan::Decode(radray::FrameSlot& slot, std::pmr::memory_resource& memory,
                                         std::span<const radray::byte> record, luciora_gpu_renderer* owner, uint32_t maxColors, std::string_view name, bool managed) {
    struct Header {
        uint32_t Opcode, Size;
        luciora_gpu_pass_layout* Layout;
        radray::Rect Area;
    } header{};
    struct Attachment {
        luciora_gpu_world_target View;
        uint32_t Clear, Flags;
        radray::gpu::ColorClearValue Value;
    };
    static_assert(sizeof(Header) == 32 && sizeof(Attachment) == 40);
    if (record.size() < sizeof(header)) return nullptr;
    std::memcpy(&header, record.data(), sizeof(header));
    if (!ResolveHandle(owner, header.Layout)) return nullptr;
    const auto& topology = header.Layout->Impl->Compatible()->GetDescription();
    if (record.size() != sizeof(header) + topology.Attachments.size() * sizeof(Attachment) ||
        std::ranges::any_of(topology.Stages, [&](const auto& stage) { return stage.Colors.size() > maxColors; })) return nullptr;
    radray::InlineVector<RasterPassPlan::Target, 8> targets;
    uint64_t clears = 0, discards = 0, dontLoad = 0;
    for (size_t i = 0; i < topology.Attachments.size(); ++i) {
        Attachment a{};
        std::memcpy(&a, record.data() + sizeof(header) + sizeof(a) * i, sizeof(a));
        if (a.Flags > 3 || a.Clear > 1 || !a.View.texture) return nullptr;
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
            auto* texture = ResolveHandle(owner, target.View.texture);
            if (!texture || target.View.mip || target.View.layer || attachment.Format != texture->Desc.Format) return nullptr;
            auto* local = FrameArray<RasterPassPlan::LocalColor>(memory, 1).data();
            using radray::gpu::TextureUse;
            const bool depth = radray::gpu::IsDepthStencilFormat(attachment.Format);
            auto usage = depth ? TextureUse::DepthStencilRead | TextureUse::DepthStencilWrite : radray::gpu::TextureUses{TextureUse::RenderTarget};
            usage |= TextureUse::PixelLocal;
            const bool memoryless = layout->IsNativeTiled() && slot.GetDevice().GetCapabilities().Features.SupportsMemorylessAttachments;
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
                                         std::span<const RasterPassPlan::Target> attachments, std::string_view name,
                                         std::span<const std::string_view> stageNames, bool world) {
    if (!layout) return nullptr;
    const auto& topology = layout->GetDescription();
    if (attachments.size() != topology.Attachments.size() || (!stageNames.empty() && stageNames.size() != topology.Stages.size())) return nullptr;
    auto* result = FrameArray<TiledRasterPlan>(memory, 1).data();
    result->_name = name;
    result->_attachments = FrameArray<RasterPassPlan::Attachment>(memory, attachments.size());
    result->Stages = FrameArray<RasterPassPlan*>(memory, topology.Stages.size());
    uint32_t width = 0, height = 0;
    for (size_t i = 0; i < attachments.size(); ++i) {
        const auto& a = attachments[i];
        auto* texture = ResolveHandle(owner, a.View.texture);
        const auto& desc = topology.Attachments[i];
        if (a.Local) {
            if (a.View.texture || a.Local->Descriptor.Format != desc.Format || a.View.mip || a.View.layer) return nullptr;
        } else {
            if (!texture || !(texture->Flags & LUCIORA_GPU_TEXTURE_ATTACHMENT) || texture->Desc.Format != desc.Format ||
                a.View.mip >= texture->Desc.MipLevels || a.View.layer >= texture->Desc.ArrayLayers || desc.Samples != 1) return nullptr;
            for (size_t j = 0; j < i; ++j)
                if (result->_attachments[j].Texture == texture) return nullptr;
        }
        const auto w = a.Local ? a.Local->Descriptor.Width : std::max(1u, texture->Desc.Width >> a.View.mip);
        const auto h = a.Local ? a.Local->Descriptor.Height : std::max(1u, texture->Desc.Height >> a.View.mip);
        if (i && (w != width || h != height)) return nullptr;
        width = w;
        height = h;
        result->_attachments[i] = {texture, {}, a.View.mip, a.View.layer, desc.Load == radray::gpu::LoadAction::Clear, a.Value, a.Local};
    }
    for (uint32_t i = 0; i < topology.Stages.size(); ++i) {
        const auto& stage = topology.Stages[i];
        radray::InlineVector<RasterPassPlan::Target, 8> colors;
        for (const auto& ref : stage.Colors)
            colors.push_back(ref.Attachment == UINT32_MAX ? RasterPassPlan::Target{} : attachments[ref.Attachment]);
        auto* depth = stage.DepthStencil.Attachment == UINT32_MAX ? nullptr : &attachments[stage.DepthStencil.Attachment];
        auto* pass = RasterPassPlan::Create(memory, owner, area, colors, depth, world, stageNames.empty() ? "RenderPearl.Subpass" : stageNames[i]);
        if (!pass) return nullptr;
        pass->_targets.Stage = slot.Emplace<radray::gpu::TiledStageTarget>(layout, i);
        result->Stages[i] = pass;
    }
    return result;
}

bool TiledRasterPlan::Replay(radray::RDGBuilder& graph, FrameTextureImports& imports, const FrameTimestamps& timestamps,
                             radray::RDGBufferHandle instanceBuffer, radray::RDGBufferHandle geometryIndirectBuffer, std::span<const std::span<KernelPass>> kernels) {
    if (!kernels.empty() && kernels.size() != Stages.size()) return false;
    bool valid = true;
    const auto& first = *Stages.front();
    const auto& layout = first._targets.Stage->Layout;
    const bool full = first._area.Width == first._width && first._area.Height == first._height;
    for (auto& a : _attachments) {
        if (a.Local && !a.Local->Handle.IsValid()) a.Local->Handle = graph.CreateTexture(a.Local->Descriptor);
        a.Handle = a.Local ? a.Local->Handle : imports.Import(a.Texture, a.Clear && full);
    }
    bool timed = false;
    for (auto* stage : Stages) {
        stage->ImportResources(graph, imports, instanceBuffer, geometryIndirectBuffer);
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
        for (size_t i = 0; i < Stages.size(); ++i) {
            auto* stage = Stages[i];
            if (!kernels.empty() && !kernels[i].empty()) {
                if (!stage->_commands.empty() || !KernelPass::RecordTiledFullscreenStage(group, stage->_name, stage->_area, *stage->_targets.Stage, kernels[i])) {
                    valid = false;
                    return;
                }
                continue;
            }
            group.AddStage(stage->_name, RasterPassPlan::StageData{stage, &timestamps}, [&](radray::RDGTiledStageBuilder& builder, RasterPassPlan::StageData&) { stage->Declare(builder, instanceBuffer, geometryIndirectBuffer); }, RasterPassPlan::Record, RasterPassPlan::Prepare);
        }
        if (timed) group.NeverCull();
    });
    if (timed) graph.AddOrderBarrier(handle);
    for (size_t i = 0; i < _attachments.size(); ++i) {
        const auto& a = _attachments[i];
        if (a.Texture && a.Texture->Texture && layout->GetDescription().Attachments[i].Store == radray::gpu::StoreAction::Store)
            graph.MarkOutput(a.Handle);
    }
    return valid;
}
}  // namespace luciora
