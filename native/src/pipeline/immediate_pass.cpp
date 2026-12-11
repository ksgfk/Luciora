#include <luciora/pipeline/immediate_pass.h>

#include <algorithm>
#include <cstring>

#include <luciora/pipeline/raster_records.h>
#include <luciora/tape/output_pass.h>

namespace luciora {
RasterPassPlan* RasterPassPlan::Decode(
    std::pmr::memory_resource& memory,
    std::span<const radray::byte> record,
    lc_renderer* owner,
    uint32_t maxColors, bool world) {
    struct Wire {
        lc_texture* Id;
        uint32_t Mip;
        uint32_t Layer;
        uint32_t Clear;
        uint32_t Reserved;
        radray::gpu::ColorClearValue Value;
    };
    static_assert(sizeof(Wire) == 40);
    wire::Pass header{};
    if (!wire::ReadRasterHeader(record, header) || header.Colors > maxColors) return nullptr;
    const bool viewModel = (header.Depth & 2u) != 0;
    header.Depth &= 1u;
    radray::InlineVector<Target, 9> attachments;
    for (uint32_t i = 0; i < header.Colors + header.Depth; ++i) {
        Wire wire{};
        std::memcpy(&wire, record.data() + sizeof(header) + i * sizeof(Wire), sizeof(wire));
        attachments.push_back({{wire.Id, wire.Mip, wire.Layer}, wire.Clear, wire.Value});
    }
    auto* pass = Create(memory, owner, header.Area, {attachments.data(), header.Colors},
                        header.Depth ? &attachments.back() : nullptr, world);
    if (pass) pass->_viewModel = viewModel;
    return pass;
}

RasterPassPlan* RasterPassPlan::Create(
    std::pmr::memory_resource& memory, lc_renderer* owner, radray::Rect area,
    std::span<const Target> colors, const Target* depth, bool world, std::string_view name, bool linearWorld) {
    auto* result = FrameArray<RasterPassPlan>(memory, 1).data();
    result->_memory = &memory;
    result->_name = name;
    result->_area = area;
    result->_colors = FrameArray<Attachment>(memory, colors.size());
    auto formats = FrameArray<radray::gpu::TextureFormat>(memory, colors.size());

    const auto bind = [&](const Target& input, Attachment& output, bool isDepth) {
        const auto& view = input.View;
        auto* texture = ResolveHandle(owner, view.texture);
        if (!texture || !(texture->Flags & LC_TEXTURE_ATTACHMENT) ||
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
    if (depth && !bind(*depth, result->_depth, true)) return nullptr;
    if (area.X < 0 || area.Y < 0 || !area.Width || !area.Height ||
        uint64_t(area.X) + area.Width > result->_width || uint64_t(area.Y) + area.Height > result->_height) return nullptr;
    result->_targets = {formats, world, result->_width, result->_height, OverlayBlend::None, linearWorld};
    return result;
}

bool RasterPassPlan::TryFoldClear(
    const lc_texture* texture,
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
    std::pmr::memory_resource& memory, std::pmr::vector<RasterOp>& ops, const lc_world_terrain& terrain,
    uint32_t stage, std::span<const lc_world_target> inputs, std::span<TerrainView> views, lc_renderer* owner) {
    auto* feature = FrameArray<TerrainFeature>(memory, 1).data();
    if (!feature->Decode(memory, terrain, stage, inputs, views, owner, _targets, _area)) return false;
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
    lc_renderer* owner, ImmediatePipeline* selected) {
    auto* draw = FrameArray<ImmediateDraw>(memory, 1).data();
    if (!draw->Decode(memory, bytes, owner, _targets, _area, selected)) return false;
    ops.emplace_back(draw);
    return true;
}

bool RasterPassPlan::AddDraw(
    std::pmr::memory_resource& memory, std::pmr::vector<RasterOp>& ops,
    const lc_world_dynamic_draw& draw, lc_renderer* owner, ImmediatePipeline* selected) {
    auto* command = FrameArray<ImmediateDraw>(memory, 1).data();
    if (!command->Decode(memory, draw, owner, _targets, _area, selected)) return false;
    ops.emplace_back(command);
    return true;
}

bool RasterPassPlan::AddInstancedGeometry(
    std::pmr::memory_resource& memory, std::pmr::vector<RasterOp>& ops, const lc_world_instance_batch& batch,
    std::span<const radray::byte> instanceUploads, std::pmr::vector<radray::gpu::DrawIndexedIndirectArguments>& indirectArgs,
    bool canIndirect, uint32_t indirectLimit, lc_renderer* owner, const StaticGeometryRegistry& staticGeometry,
    const TerrainResidency& terrain, ImmediatePipeline* selected) {
    auto* feature = FrameArray<InstancedGeometryFeature>(memory, 1).data();
    if (!feature->Decode(memory, batch, instanceUploads, indirectArgs, canIndirect, indirectLimit,
                         owner, staticGeometry, terrain, _targets, _area, selected)) return false;
    AddInstanceFeature(*feature, ops);
    return true;
}

void RasterPassPlan::AddInstanceFeature(InstancedGeometryFeature& decoded, std::pmr::vector<RasterOp>& ops) {
    auto* feature = &decoded;
    _needInstanceBuffer = true;
    _needGeometryIndirect |= feature->UsesIndirect();
    ops.emplace_back(feature);
}

void RasterPassPlan::WriteTimestamp(std::pmr::vector<RasterOp>& ops, uint32_t physicalIndex) {
    ops.emplace_back(physicalIndex);
    _containsTimestamp = true;
}

void RasterPassPlan::Finish(std::pmr::memory_resource& memory, const std::pmr::vector<RasterOp>& ops) {
    _commands = FreezeFrameArray(memory, ops);
}

void RasterPassPlan::Measure(lc_frame_metrics& metrics) const {
    for (const auto& command : _commands) {
        if (auto* draw = command.Get<ImmediateDraw>()) {
            ++metrics.scene_calls;
            metrics.bind_calls += draw->BindingCount();
        } else if (auto* staticGeometry = command.Get<InstancedGeometryFeature>()) {
            metrics.scene_calls += staticGeometry->DrawCount();
            metrics.bind_calls += staticGeometry->BindingCount();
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

bool RasterPassPlan::Samples(const lc_texture* texture) const noexcept {
    return std::ranges::any_of(_commands, [texture](const RasterOp& op) {
        const auto* draw = op.Get<ImmediateDraw>();
        return draw && draw->Samples(texture);
    });
}

bool RasterPassPlan::RetargetViewModel(LocalColor& scene) {
    if (!_viewModel || !CanReplayOverlay() || Samples(_colors[0].Texture)) return false;
    for (const auto& op : _commands) {
        const auto* draw = op.Get<ImmediateDraw>();
        if (draw && !draw->PrepareLinearWorld()) return false;
    }
    for (const auto& op : _commands)
        if (auto* draw = op.Get<ImmediateDraw>()) draw->SelectLinearWorld();
    _colors[0] = {};
    _colors[0].Local = &scene;
    _targets.Formats = {&scene.Descriptor.Format, 1};
    _targets.World = _targets.LinearWorld = true;
    _name = "UrpViewModel";
    return true;
}

bool RasterPassPlan::CanReplayOverlay() const noexcept {
    return _colors.size() == 1 && !_colors[0].Clear && !_colors[0].Mip && !_colors[0].Layer &&
           std::ranges::all_of(_commands, [](const RasterOp& op) { return op.Get<ImmediateDraw>() || op.Get<uint32_t>(); });
}

void RasterPassPlan::ReplayOverlay(radray::RDGBuilder& graph, FrameTextureImports& imports, const FrameTimestamps& timestamps,
                                   SrpShaderLibrary& shaders, LocalColor& world, LocalColor& ui) {
    auto& memory = *_memory;
    auto replay = [&](std::span<RasterOp> commands, LocalColor* target, OverlayBlend mode) {
        auto* pass = FrameArray<RasterPassPlan>(memory, 1).data();
        *pass = *this;
        pass->_commands = commands;
        pass->_colors = FrameArray<Attachment>(memory, 1);
        pass->_colors.front() = _colors.front();
        if (target) {
            pass->_name = "HDR overlay";
            pass->_colors.front() = {};
            pass->_colors.front().Local = target;
            pass->_targets.Formats = {&target->Descriptor.Format, 1};
            pass->_targets.Overlay = mode;
            pass->_containsTimestamp = false;
            pass->_commands = FrameArray<RasterOp>(memory, commands.size());
            for (size_t i = 0; i < commands.size(); ++i)
                pass->_commands[i] = RasterOp(commands[i].Get<ImmediateDraw>()->Clone(pass->_targets));
        }
        pass->Replay(graph, imports, timestamps, {}, {});
    };
    if (_depth.Clear) {
        auto* clear = FrameArray<RasterPassPlan>(memory, 1).data();
        *clear = *this;
        clear->_commands = {};
        clear->_containsTimestamp = false;
        clear->Replay(graph, imports, timestamps, {}, {});
        _depth.Clear = false;
    }
    auto remaining = _commands;
    while (!remaining.empty()) {
        const auto* draw = remaining.front().Get<ImmediateDraw>();
        if (!draw) {
            replay(remaining.first(1), nullptr, OverlayBlend::None);
            remaining = remaining.subspan(1);
            continue;
        }
        const auto mode = draw->OverlayMode();
        size_t count = 1;
        while (!draw->WritesDepth() && count < remaining.size() && remaining[count].Get<ImmediateDraw>() && !remaining[count].Get<ImmediateDraw>()->WritesDepth() && remaining[count].Get<ImmediateDraw>()->OverlayMode() == mode)
            ++count;
        const auto group = remaining.first(count);
        remaining = remaining.subspan(count);
        if (!ui.Handle.IsValid() && mode != OverlayBlend::Attenuate) {
            ui.Handle = graph.CreateTexture(ui.Descriptor);
            graph.AddClearColor(ui.Handle, {});
        }
        if (mode == OverlayBlend::Attenuate) replay(group, &world, mode);
        if (mode == OverlayBlend::CrosshairMask) {
            auto* mask = FrameArray<LocalColor>(memory, 1).data();
            mask->Descriptor = ui.Descriptor;
            mask->Handle = graph.CreateTexture(mask->Descriptor);
            graph.AddClearColor(mask->Handle, {});
            replay(group, mask, mode);
            replay(group, nullptr, OverlayBlend::None);
            OutputPassResources::AddCrosshair(graph, shaders, imports.Import(_colors[0].Texture), mask->Handle, ui.Handle);
        } else {
            if (ui.Handle.IsValid()) replay(group, &ui, mode);
            replay(group, nullptr, OverlayBlend::None);
        }
    }
}

void RasterPassPlan::Replay(
    radray::RDGBuilder& graph,
    FrameTextureImports& imports,
    const FrameTimestamps& timestamps,
    radray::RDGBufferHandle instanceBuffer,
    radray::RDGBufferHandle geometryIndirectBuffer) {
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
    if (_depth.Texture) {
        depth = imports.Import(
            _depth.Texture,
            _depth.Clear && full &&
                !(radray::gpu::GetTextureFormatAspects(_depth.Texture->Desc.Format) & radray::gpu::TextureAspect::Stencil));
    }
    for (auto& command : _commands) {
        if (auto* draw = command.Get<ImmediateDraw>())
            draw->Import(graph, imports);
        else if (auto* terrain = command.Get<TerrainFeature>())
            terrain->Import(graph, imports);
        else if (auto* staticGeometry = command.Get<InstancedGeometryFeature>()) {
            staticGeometry->Import(graph, imports, instanceBuffer, geometryIndirectBuffer);
        }
    }
    struct Data {
        RasterPassPlan* Pass;
        const FrameTimestamps* Queries;
    };
    auto pass = graph.AddRasterPass(
        _name,
        Data{this, &timestamps},
        +[](const Data& data, radray::RDGRasterPassContext& context) noexcept {
            auto& encoder = context.GetEncoder();
            encoder.SetViewport({0, 0, float(data.Pass->_width), float(data.Pass->_height), 0, 1});
            encoder.SetScissor(data.Pass->_area);
            ImmediatePassStateCache stateCache{};
            stateCache.SeedScissor(data.Pass->_area);
            const bool profile = data.Queries->SamplingWorld() &&
                                 (data.Pass->_name == "VanillaOpaquePass" || data.Pass->_name.starts_with("VanillaOit"));
            const char* previous = nullptr;
            uint32_t zone = UINT32_MAX;
            for (const auto& command : data.Pass->_commands) {
                if (profile) {
                    constexpr const char* kNames[]{"Luciora.GPU.Solid.Ns", "Luciora.GPU.Cutout.Ns", "Luciora.GPU.Translucent.Ns",
                                                   "Luciora.GPU.OitBoundsTerrain.Ns", "Luciora.GPU.OitTransmittanceTerrain.Ns", "Luciora.GPU.OitAccumulateTerrain.Ns"};
                    const auto* terrain = command.Get<TerrainFeature>();
                    const char* name = terrain ? kNames[terrain->Stage] : (data.Pass->_name == "VanillaOpaquePass" ? "Luciora.GPU.OpaqueFeatures.Ns" : "Luciora.GPU.OitOther.Ns");
                    if (name != previous) {
                        data.Queries->EndWorldZone(*encoder.GetCommandBuffer(), zone);
                        zone = data.Queries->BeginWorldZone(*encoder.GetCommandBuffer(), name);
                        previous = name;
                    }
                }
                if (auto* viewport = command.Get<radray::Rect>()) {
                    encoder.SetViewport({float(viewport->X), float(viewport->Y), float(viewport->Width ? viewport->Width : data.Pass->_width),
                                         float(viewport->Height ? viewport->Height : data.Pass->_height), 0, 1});
                } else if (auto idx = command.Get<uint32_t>()) {
                    data.Queries->WriteInline(*encoder.GetCommandBuffer(), *idx);
                } else if (auto* draw = command.Get<ImmediateDraw>()) {
                    if (!draw->Record(encoder, stateCache)) return false;
                } else if (auto* staticGeometry = command.Get<InstancedGeometryFeature>()) {
                    if (!staticGeometry->Record(encoder, stateCache)) return false;
                } else {
                    if (!command.Get<TerrainFeature>()->Record(encoder)) return false;
                    const auto scissor = command.Get<TerrainFeature>()->Scissor;
                    encoder.SetScissor(scissor);
                    stateCache.Invalidate();
                    stateCache.SeedScissor(scissor);
                }
            }
            if (profile) data.Queries->EndWorldZone(*encoder.GetCommandBuffer(), zone);
            return encoder.IsValid();
        },
        +[](Data& data, radray::RDGPrepareContext& ctx) noexcept {
            const auto& depthTex = data.Pass->_depth.Texture;
            const auto format = depthTex ? depthTex->Desc.Format : radray::gpu::TextureFormat::UNKNOWN;
            for (auto& cmd : data.Pass->_commands) {
                if (auto* draw = cmd.Get<ImmediateDraw>(); draw && !draw->Prepare(ctx, format)) return false;
                if (auto* terrain = cmd.Get<TerrainFeature>(); terrain && !terrain->Prepare(ctx, format)) return false;
                if (auto* staticGeometry = cmd.Get<InstancedGeometryFeature>(); staticGeometry && !staticGeometry->Prepare(ctx, format)) {
                    return false;
                }
            }
            return true;
        });
    for (auto& command : _commands) {
        if (auto* draw = command.Get<ImmediateDraw>())
            draw->Declare(pass);
        else if (auto* terrain = command.Get<TerrainFeature>())
            terrain->Declare(pass);
        else if (auto* staticGeometry = command.Get<InstancedGeometryFeature>())
            staticGeometry->Declare(pass);
    }
    if (_needInstanceBuffer && instanceBuffer.IsValid()) pass.ReadBuffer(instanceBuffer, radray::gpu::BufferState::Vertex);
    if (_needGeometryIndirect && geometryIndirectBuffer.IsValid()) pass.ReadBuffer(geometryIndirectBuffer, radray::gpu::BufferState::Indirect);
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
        const auto aspects = radray::gpu::GetTextureFormatAspects(a.Texture->Desc.Format);
        pass.SetDepthStencil(
            depth,
            radray::gpu::TextureState::DepthWrite,
            a.Clear ? radray::gpu::LoadAction::Clear : radray::gpu::LoadAction::Load,
            radray::gpu::StoreAction::Store,
            aspects & radray::gpu::TextureAspect::Stencil ? radray::gpu::LoadAction::Load : radray::gpu::LoadAction::DontCare,
            aspects & radray::gpu::TextureAspect::Stencil ? radray::gpu::StoreAction::Store : radray::gpu::StoreAction::Discard,
            {a.Value.Value[0], 0},
            radray::RDGAttachmentSlice{a.Mip, a.Layer, 1});
        if (a.Texture->Texture) graph.MarkOutput(depth);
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

bool RasterPassPlan::WritesColor(const lc_texture* texture) const noexcept {
    return std::ranges::any_of(_colors, [texture](const Attachment& color) { return color.Texture == texture; });
}

uint32_t RasterPassPlan::ColorCount() const noexcept { return static_cast<uint32_t>(_colors.size()); }

void RasterPassPlan::LoadAttachments() noexcept {
    for (auto& color : _colors) color.Clear = false;
    _depth.Clear = false;
}
}  // namespace luciora
