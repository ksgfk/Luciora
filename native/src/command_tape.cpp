#include <raynium/command_tape.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <numeric>
#include <optional>
#include <utility>

#include <radray/logger.h>
#include <raynium/batch_envelope.h>
#include <raynium/frame_blackboard.h>
#include <raynium/output_pass.h>
#include <raynium/raster_records.h>
#include <raynium/scriptable_renderer.h>

namespace raynium {
namespace {
enum class Opcode : uint32_t {
    ClearColor = 1,
    ClearDepth,
    CaptureColor,
    UploadTexture,
    CopyTexture,
    BlitToSurface,
    WriteTimestamp,
    WriteBufferBytes,
    CopyBufferBytes,
    BufferToTexture,
    TextureToBuffer,
    BeginPass,
    EndPass,
    Draw,
    RetainedTerrain,
    InstancedGeometry,
    BlitMaterial,
    BlitRegisteredMaterial,
    BeginWorldDraws,
    EndWorldDraws,
    ExecuteWorldPipeline,
    SetWorldDrawMetadata,
    SetWorldDrawOrigin,
    WorldDrawAlternative,
    WorldInstancedAlternative,
    BeginWorldFrame,
    ExecuteWorldFrame,
    BindWorldAttachment,
    SetWorldView,
    WorldRenderEvent
};

struct Header {
    Opcode Op;
    uint32_t Size;
};

struct WorldPassFilter {
    uint32_t Stream, FirstQueue, LastQueue, LayerMask, Required, Excluded;
};

bool ReadWorldTags(std::span<const radray::byte> bytes, std::pmr::memory_resource& memory, const SrpShaderLibrary& shaders,
                   std::span<const radray::MaterialTag>& result) {
    static_assert(sizeof(radray::MaterialTag) == 8 && std::is_trivially_copyable_v<radray::MaterialTag>);
    if (bytes.size() % sizeof(radray::MaterialTag)) return false;
    auto tags = FrameArray<radray::MaterialTag>(memory, bytes.size() / sizeof(radray::MaterialTag));
    if (!tags.empty()) std::memcpy(tags.data(), bytes.data(), bytes.size());
    for (auto tag : tags) if (!shaders.HasTag(tag.Key) || !shaders.HasTag(tag.Value)) return false;
    result = tags;
    return true;
}

bool ReadWorldMaterial(const OrderedWorldDrawRef& draw, rn_renderer* owner, const SrpShaderLibrary& shaders, const MaterialArchetype*& material, ImmediatePipeline*& program) {
    size_t offset = offsetof(wire::Draw, Pipeline);
    static_assert(offsetof(wire::Draw, Pipeline) == offsetof(wire::Geometry, Pipeline));
    if (draw.Type == OrderedWorldDrawRef::Kind::Terrain) {
        offset = sizeof(wire::Terrain);
        if (draw.Record.size() == offset) {
            material = shaders.Builtin("raynium:terrain");
            return true;
        }
    }
    if (draw.Record.size() < offset + sizeof(rn_pipeline*)) return false;
    rn_pipeline* id{};
    std::memcpy(&id, draw.Record.data() + offset, sizeof(id));
    const auto* pipeline = ResolveHandle(owner, id);
    if (!pipeline) return false;
    material = shaders.Material(pipeline->MaterialHandle);
    program = pipeline->Impl.get();
    return true;
}

struct WireRegion {
    rn_texture* Id;
    uint32_t Mip;
    uint32_t Layer;
    uint32_t X;
    uint32_t Y;
    uint32_t Width;
    uint32_t Height;
};

struct WireClear {
    Header Head;
    WireRegion Target;
    float Value[4];
};

struct WireCapture {
    Header Head;
    WireRegion Source;
    uint64_t Id;
};

struct WireUpload {
    Header Head;
    WireRegion Target;
    uint32_t Pitch;
    uint32_t Reserved;
    uint64_t Offset;
};

struct WireWriteBuffer {
    Header Head;
    rn_buffer* Id;
    uint64_t Offset;
    uint64_t Size;
    uint64_t UploadOffset;
};

struct WireBlit {
    Header Head;
    rn_texture* Texture;
    uint32_t Mip;
    uint32_t Reserved;
};

struct WireCopy {
    Header Head;
    WireRegion Source;
    WireRegion Destination;
};

static_assert(sizeof(WireClear) == 56 && sizeof(WireCapture) == 48 && sizeof(WireUpload) == 56 && sizeof(WireCopy) == 72);

template <class T>
bool Read(std::span<const radray::byte> bytes, T& record) {
    if (bytes.size() != sizeof(T)) return false;
    std::memcpy(&record, bytes.data(), sizeof(T));
    return true;
}

void CopyBytes(
    radray::RDGBuilder& graph,
    radray::RDGBufferHandle source,
    uint64_t srcOffset,
    radray::RDGBufferHandle destination,
    uint64_t dstOffset,
    uint64_t size) {
    struct Pass {
        radray::RDGBufferHandle Src;
        radray::RDGBufferHandle Dst;
        uint64_t SrcOffset;
        uint64_t DstOffset;
        uint64_t Size;
    };
    graph.AddCopyPass(
             "Raynium buffer copy",
             Pass{source, destination, srcOffset, dstOffset, size},
             +[](const Pass& pass, radray::RDGCopyPassContext& ctx) noexcept {
                 const auto from = ctx.ResolveBuffer(pass.Src);
                 const auto to = ctx.ResolveBuffer(pass.Dst);
                 ctx.GetCommandBuffer().CopyBufferToBuffer(to.Buffer.Get(), to.Offset + pass.DstOffset, from.Buffer.Get(), from.Offset + pass.SrcOffset, pass.Size);
                 return true;
             })
        .ReadBuffer(source)
        .WriteBuffer(destination);
}


}  // namespace

TapeCompiler::TapeCompiler(radray::FrameSlot& slot)
    : _slot(slot),
      _viewStorage(&slot.GetMemoryResource()),
      _uploads(&slot.GetMemoryResource()),
      _args(&slot.GetMemoryResource()),
      _timestamps(&slot.GetMemoryResource()) {}

std::pmr::vector<GeometryUpload>& TapeCompiler::WorldUploads() noexcept {
    return _uploads;
}

void TapeCompiler::FinishUploads() noexcept {
    _worldUploads = _uploads;
}

void FrameTapePlan::Measure(rn_frame_metrics& metrics) const {
    for (const auto& view : _views) {
        for (const auto& geometry : view.Uploads) metrics.terrain_upload_bytes += geometry.Source.GetMaxSize();
    }
    for (const auto& geometry : _worldUploads) metrics.scene_upload_bytes += geometry.Source.GetMaxSize();
    metrics.scene_upload_bytes += _instanceUploads.size();
    metrics.scene_upload_bytes += uint64_t(_geometryIndirectArgs.size()) * sizeof(radray::gpu::DrawIndexedIndirectArguments);
    MeasureCommands(_commands, metrics);
}

void FrameTapePlan::MeasureCommands(std::span<const TapeOp> commands, rn_frame_metrics& metrics) {
    for (const auto& command : commands) {
        if (const auto* raster = command.Get<RasterPassPlan>())
            raster->Measure(metrics);
        else if (const auto* world = command.Get<ExecuteWorldPipeline>()) {
            for (const auto& pass : world->Passes) if (pass.Draw) pass.Draw->Measure(metrics);
        }
        else if (const auto* world = command.Get<WorldFrame>())
            MeasureCommands(world->Steps, metrics);
        else if (const auto* upload = command.Get<Upload>())
            metrics.texture_upload_bytes += upload->Pixels.size();
        else if (const auto* write = command.Get<WriteBuffer>())
            metrics.scene_upload_bytes += write->Borrowed.size();
    }
}

void FrameTapePlan::ScheduleVanillaEvents(std::pmr::vector<TapeOp>& steps, std::span<const TapeOp> commands,
                                         const ScriptableRenderer& renderer, size_t builtin) {
    int64_t next = INT32_MIN;
    const auto emitFeatures = [&](WorldEvent window) {
        const auto first = std::max<int64_t>(next, window.First);
        if (first > window.Last) return;
        next = int64_t(window.Last) + 1;
        auto pass = std::ranges::lower_bound(renderer.Passes, first, {}, &ScriptableRenderPass::Event);
        for (; pass != renderer.Passes.end() && pass->Event <= window.Last; ++pass) {
            if (pass->RecordedVanilla) continue;
            if (pass->Image) {
                steps.emplace_back(ImageStep{&*pass->Image});
                continue;
            }
            const auto index = size_t(pass - renderer.Passes.begin());
            for (const auto& op : commands)
                if (const auto* stage = op.Get<ExecuteWorldPipeline>()) steps.emplace_back(stage->Passes[index].Draw);
        }
    };
    for (const auto& op : commands) {
        if (auto event = op.Get<WorldEvent>()) {
            emitFeatures(*event);
        } else if (const auto* stage = op.Get<ExecuteWorldPipeline>()) {
            if (stage->VanillaSteps.empty()) steps.emplace_back(stage->Passes[builtin].Draw);
            for (const auto& part : stage->VanillaSteps) {
                if (part.Draw) steps.emplace_back(part.Draw);
                else emitFeatures(part.Event);
            }
        } else steps.push_back(op);
    }
}

FrameTapePlan::WorldFrame FrameTapePlan::ScheduleWorldFrame(RasterPassPlan& main, std::span<const TapeOp> commands,
    const ScriptableRenderer& renderer, std::pmr::memory_resource& scratch, std::pmr::memory_resource& memory) {
    std::pmr::vector<TapeOp> steps(&scratch);
    if (main.HasClear()) steps.emplace_back(&main);
    if (!commands.empty() && commands.front().Get<WorldEvent>()) {
        const auto builtin = std::ranges::find(renderer.Passes, true, &ScriptableRenderPass::RecordedVanilla);
        ScheduleVanillaEvents(steps, commands, renderer, size_t(builtin - renderer.Passes.begin()));
        return {&main, FreezeFrameArray(memory, steps), &memory};
    }
    size_t firstStage = 0;
    while (firstStage < commands.size() && !commands[firstStage].Get<ExecuteWorldPipeline>()) ++firstStage;
    const bool recordedRaster = std::ranges::any_of(renderer.Passes, [](const auto& pass) {
        return !pass.Image && pass.LightMode.empty();
    });
    for (const auto& prefix : commands.first(firstStage)) {
        if (recordedRaster || (!prefix.Get<RasterPassPlan>() && !prefix.Get<DataDrivenBlitPass>())) steps.push_back(prefix);
    }
    commands = commands.subspan(firstStage);
    // Uploads and copies retain their original positions in the first geometry traversal. Vanilla's
    // auxiliary raster work (depth patches, bounds culling, composite) accompanies its recorded stages.
    bool transferred = false, vanillaRaster = false;
    for (size_t i = 0; i < renderer.Passes.size(); ++i) {
        const auto& pass = renderer.Passes[i];
        if (pass.Image) {
            steps.emplace_back(ImageStep{&*pass.Image});
            continue;
        }
        const bool auxiliary = pass.LightMode.empty() && !vanillaRaster;
        for (const auto& command : commands) {
            if (const auto* stage = command.Get<ExecuteWorldPipeline>()) {
                steps.emplace_back(stage->Passes[i].Draw);
            } else if (command.Get<RasterPassPlan>() || command.Get<DataDrivenBlitPass>()) {
                if (auxiliary) steps.push_back(command);
            } else if (!transferred) steps.push_back(command);
        }
        vanillaRaster |= auxiliary;
        transferred = true;
    }
    if (!transferred) for (const auto& command : commands) {
        if (!command.Get<ExecuteWorldPipeline>() && !command.Get<RasterPassPlan>() && !command.Get<DataDrivenBlitPass>()) steps.push_back(command);
    }
    return {&main, FreezeFrameArray(memory, steps), &memory};
}

bool TapeCompiler::PrepareViews(
    const rn_batch_desc& batch,
    TerrainResidency& terrain,
    rn_renderer* owner,
    const MeshPassResources& mesh,
    bool indirect) {
    auto& slot = _slot;
    if (batch.struct_size != sizeof(batch) || batch.view_reserved || (batch.view_count && !batch.views) || batch.view_count > 65536) {
        return false;
    }
    _viewStorage.reserve(batch.view_count);
    for (size_t i = 0; i < batch.view_count; ++i) _viewStorage.emplace_back(slot.GetMemoryResource());
    _views = _viewStorage;
    _backend = slot.GetDevice().GetBackend();
    const auto& caps = slot.GetDevice().GetCapabilities();
    for (size_t i = 0; i < _views.size(); ++i) {
        auto& view = _views[i];
        auto& cache = terrain.View(i);
        view.Draws = &cache.Draws;
        view.Mesh = &mesh;
        view.VertexPool = &terrain.VertexPool();
        view.TranslucentVertexPool = &terrain.TranslucentVertexPool();
        view.QuadIndexPool = &terrain.QuadIndexPool();
        view.TranslucentIndexPool = &terrain.TranslucentIndexPool();
        view.Capabilities = &caps;
        view.UseIndirect = indirect;
        view.IndirectLimit = caps.Limits.MaxDrawIndirectCount;
        if (!terrain.PrepareFrame(owner, batch.views[i], mesh, {slot, view.Uploads, cache, indirect}, view.Frame)) return false;
    }
    return true;
}

bool TapeCompiler::Compile(
    const rn_batch_desc& batch,
    rn_renderer* owner,
    const SrpShaderLibrary& shaders,
    const ScriptableRenderer& worldRenderer,
    const StaticGeometryRegistry& staticGeometry,
    const TerrainResidency& terrain,
    FrameReadbacks& frame,
    const std::function<bool(uint64_t, uint32_t, uint32_t)>& reserveCapture,
    FrameTimestamps& timestamps) {
    auto& device = _slot.GetDevice();
    const auto& caps = device.GetCapabilities();
    auto& memory = _slot.GetMemoryResource();
    std::pmr::vector<TapeOp> ops(&_slot.GetScratchMemoryResource());
    std::pmr::vector<RasterOp> rasterOps(&_slot.GetScratchMemoryResource());
    std::pmr::vector<OrderedWorldDrawRef> worldItems(&_slot.GetScratchMemoryResource());
    std::pmr::vector<WorldDrawStream> streams(&_slot.GetScratchMemoryResource());
    auto append = [&]<class T>(T payload) -> decltype(auto) {
        if constexpr (TapeOp::template kInline<T>) {
            ops.emplace_back(payload);
        } else {
            auto* entry = FrameArray<T>(memory, 1).data();
            *entry = payload;
            ops.emplace_back(entry);
            return *entry;
        }
    };
    radray::InlineVector<Clear, 4> pendingClears;
    const auto flushClears = [&](RasterPassPlan* pass = nullptr) {
        for (const auto& clear : pendingClears) {
            const auto& target = clear.Target;
            if (!pass || !pass->TryFoldClear(target.Texture, target.Area.MipLevel, target.Area.ArrayLayer, clear.Value)) {
                append(clear);
            }
        }
        pendingClears.clear();
    };
    const uint32_t maxColors = caps.Limits.MaxColorAttachments;
    const bool canGeometryIndirect = caps.Features.IndirectDraw && caps.Features.IndirectFirstInstance && caps.Limits.MaxDrawIndirectCount >= 2;
    const uint32_t indirectLimit = caps.Limits.MaxDrawIndirectCount;
    if (batch.struct_size != sizeof(batch) || (batch.flags & ~RN_BATCH_MEASURE) || batch.reserved || batch.capture_reserved || batch.query_reserved ||
        (batch.dirty_count && !batch.dirty_ranges) ||
        (batch.command_bytes && !batch.commands) || (batch.upload_bytes && !batch.uploads) ||
        (batch.capture_count && !batch.captures) || batch.capture_count > 4096 || (batch.query_count && !batch.queries) ||
        batch.command_bytes > PTRDIFF_MAX || batch.upload_bytes > PTRDIFF_MAX ||
        (batch.instance_upload_bytes && !batch.instance_uploads) || batch.instance_upload_bytes > PTRDIFF_MAX) {
        RADRAY_ERR_LOG("Invalid command batch descriptor");
        return false;
    }
    const auto resolve = [&](const WireRegion& wire, Region& result) {
        auto* entry = ResolveHandle(owner, wire.Id);
        if (!entry || wire.Mip >= entry->Desc.MipLevels || wire.Layer >= entry->Desc.ArrayLayers) return false;
        const uint32_t width = std::max(1u, entry->Desc.Width >> wire.Mip);
        const uint32_t height = std::max(1u, entry->Desc.Height >> wire.Mip);
        if (!wire.Width || !wire.Height || uint64_t(wire.X) + wire.Width > width || uint64_t(wire.Y) + wire.Height > height) {
            return false;
        }
        result = {entry, {wire.Mip, wire.Layer, wire.X, wire.Y, wire.Width, wire.Height}, wire.Width == width && wire.Height == height};
        return true;
    };
    std::span commands{static_cast<const radray::byte*>(batch.commands), size_t(batch.command_bytes)};
    const std::span uploads{static_cast<const radray::byte*>(batch.uploads), size_t(batch.upload_bytes)};
    _instanceUploads = {static_cast<const radray::byte*>(batch.instance_uploads), size_t(batch.instance_upload_bytes)};
    bool hasBlit = false;
    uint32_t captures = 0;
    uint32_t queries = 0;
    RasterPassPlan* raster = nullptr;
    RasterPassPlan* worldMain = nullptr;
    std::span<const radray::byte> mainTarget;
    FrameBlackboard::Attachments worldAttachments{};
    const rn_world_state* worldView = nullptr;
    size_t worldBegin = 0;
    bool collecting = false;
    bool vanillaEvents = false;
    WorldDrawMetadata drawMetadata{};
    const auto decodeDraw = [&](RasterPassPlan& target, OrderedWorldDrawRef item, ImmediatePipeline* selected = nullptr) {
        switch (item.Type) {
            case OrderedWorldDrawRef::Kind::Immediate:
                return target.AddDraw(memory, rasterOps, item.Record, owner, selected);
            case OrderedWorldDrawRef::Kind::Terrain:
                return target.AddTerrain(memory, rasterOps, item.Record, _views, owner, selected);
            case OrderedWorldDrawRef::Kind::Instanced:
                return target.AddInstancedGeometry(memory, rasterOps, item.Record, _instanceUploads, _args, canGeometryIndirect, indirectLimit, owner, staticGeometry, terrain, selected);
            case OrderedWorldDrawRef::Kind::Event: break;
        }
        return false;
    };
    while (!commands.empty()) {
        Header header{};
        if (commands.size() < sizeof(header)) return false;
        std::memcpy(&header, commands.data(), sizeof(header));
        if (header.Size < sizeof(header) || header.Size > commands.size() || header.Size % 8) return false;
        const auto bytes = commands.first(header.Size);
        commands = commands.subspan(header.Size);
        const bool alternative = header.Op == Opcode::WorldDrawAlternative || header.Op == Opcode::WorldInstancedAlternative;
        if (collecting && !alternative && header.Op != Opcode::EndWorldDraws && header.Op != Opcode::WorldRenderEvent && header.Op != Opcode::SetWorldDrawMetadata && header.Op != Opcode::SetWorldDrawOrigin && header.Op != Opcode::Draw &&
            header.Op != Opcode::InstancedGeometry && header.Op != Opcode::RetainedTerrain) return false;
        if (raster && header.Op != Opcode::RetainedTerrain && header.Op != Opcode::InstancedGeometry &&
            header.Op != Opcode::Draw &&
            header.Op != Opcode::WriteTimestamp && header.Op != Opcode::EndPass) {
            return false;
        }
        // Buffer-only transfers cannot observe or modify a pending texture clear.
        const bool bufferOnly = header.Op == Opcode::WriteBufferBytes || header.Op == Opcode::CopyBufferBytes;
        if (!collecting && !bufferOnly && header.Op != Opcode::BeginWorldDraws && header.Op != Opcode::ExecuteWorldPipeline &&
            header.Op != Opcode::BeginPass && header.Op != Opcode::ClearColor && header.Op != Opcode::ClearDepth) {
            flushClears();
        }
        Region region{};
        switch (header.Op) {
            case Opcode::ClearColor:
            case Opcode::ClearDepth: {
                WireClear wire{};
                if (!Read(bytes, wire) || !resolve(wire.Target, region)) return false;
                const auto& desc = region.Texture->Desc;
                const bool depth = header.Op == Opcode::ClearDepth;
                if (depth != radray::gpu::IsDepthStencilFormat(desc.Format) ||
                    !(desc.Usage & (depth ? radray::gpu::TextureUse::DepthStencilWrite : radray::gpu::TextureUse::RenderTarget))) {
                    return false;
                }
                if (depth && !(wire.Value[0] >= 0 && wire.Value[0] <= 1)) return false;
                radray::gpu::ColorClearValue value{};
                std::copy_n(wire.Value, 4, value.Value.begin());
                if (!region.Full || (radray::gpu::GetTextureFormatAspects(desc.Format) & radray::gpu::TextureAspect::Stencil)) {
                    flushClears();
                    append(Clear{region, value});
                    break;
                }
                const auto previous = std::find_if(pendingClears.begin(), pendingClears.end(), [&](const Clear& clear) {
                    return clear.Target.Texture == region.Texture && clear.Target.Area.MipLevel == region.Area.MipLevel &&
                           clear.Target.Area.ArrayLayer == region.Area.ArrayLayer;
                });
                if (previous != pendingClears.end()) {
                    previous->Value = value;
                } else {
                    if (pendingClears.size() == 4) {
                        append(pendingClears.front());
                        std::move(pendingClears.begin() + 1, pendingClears.end(), pendingClears.begin());
                        pendingClears.pop_back();
                    }
                    pendingClears.push_back({region, value});
                }
                break;
            }
            case Opcode::CaptureColor: {
                WireCapture wire{};
                if (!Read(bytes, wire) || !wire.Id || captures >= batch.capture_count || batch.captures[captures++] != wire.Id ||
                    !resolve(wire.Source, region)) {
                    return false;
                }
                const auto& desc = region.Texture->Desc;
                if (desc.Format != radray::gpu::TextureFormat::RGBA8_UNORM || !(desc.Usage & radray::gpu::TextureUse::CopySource)) {
                    return false;
                }
                if (!reserveCapture(wire.Id, region.Area.Width, region.Area.Height)) return false;
                append(Capture{region, wire.Id});
                break;
            }
            case Opcode::UploadTexture: {
                WireUpload wire{};
                if (!Read(bytes, wire) || !resolve(wire.Target, region)) return false;
                const auto format = region.Texture->Desc.Format;
                if (radray::gpu::IsDepthStencilFormat(format)) return false;
                const uint64_t row = uint64_t(wire.Target.Width) * radray::gpu::GetTextureFormatBytesPerPixel(format);
                const uint64_t size = uint64_t(wire.Pitch) * (wire.Target.Height - 1) + row;
                if (wire.Pitch < row || wire.Offset > uploads.size() || size > uploads.size() - wire.Offset) return false;
                auto pixels = uploads.subspan(wire.Offset, size);
                append(Upload{region, pixels, wire.Pitch});
                break;
            }
            case Opcode::CopyTexture: {
                WireCopy wire{};
                Region destination{};
                if (!Read(bytes, wire) || !resolve(wire.Source, region) || !resolve(wire.Destination, destination)) return false;
                const auto& src = region.Texture->Desc;
                if (!(src.Usage & radray::gpu::TextureUse::CopySource) || src.Format != destination.Texture->Desc.Format ||
                    wire.Source.Width != wire.Destination.Width || wire.Source.Height != wire.Destination.Height ||
                    (radray::gpu::GetTextureFormatAspects(src.Format) & radray::gpu::TextureAspect::Stencil) ||
                    (radray::gpu::IsDepthStencilFormat(src.Format) && !(region.Full && destination.Full))) {
                    return false;
                }
                const auto& a = wire.Source;
                const auto& b = wire.Destination;
                if (a.Id == b.Id && a.Mip == b.Mip && a.Layer == b.Layer && a.X < b.X + b.Width && b.X < a.X + a.Width &&
                    a.Y < b.Y + b.Height && b.Y < a.Y + a.Height) {
                    return false;
                }
                append(Copy{region, destination});
                break;
            }
            case Opcode::BlitMaterial:
            case Opcode::BlitRegisteredMaterial: {
                auto pass = DataDrivenBlitPass::Decode(bytes.subspan(sizeof(Header)), owner, memory,
                    header.Op == Opcode::BlitRegisteredMaterial ? &shaders : nullptr);
                if (!pass) return false;
                append(*pass);
                break;
            }
            case Opcode::BlitToSurface: {
                WireBlit wire{};
                if (!Read(bytes, wire) || !batch.surface || hasBlit) return false;
                auto* entry = ResolveHandle(owner, wire.Texture);
                if (!entry || wire.Mip >= entry->Desc.MipLevels || entry->Desc.ArrayLayers != 1 ||
                    !(entry->Flags & RN_TEXTURE_READBACK) ||
                    radray::gpu::IsDepthStencilFormat(entry->Desc.Format) ||
                    radray::gpu::IsUintFormat(entry->Desc.Format) ||
                    radray::gpu::IsSintFormat(entry->Desc.Format)) {
                    return false;
                }
                hasBlit = true;
                append(Blit{{
                    entry,
                    {wire.Mip, 0, 0, 0, std::max(1u, entry->Desc.Width >> wire.Mip), std::max(1u, entry->Desc.Height >> wire.Mip)},
                    true,
                }});
                break;
            }
            case Opcode::WriteTimestamp: {
                struct WireTimestamp {
                    Header Head;
                    rn_query_pool* Pool;
                    uint32_t Slot;
                    uint32_t Reserved;
                } wire{};
                if (!Read(bytes, wire) || wire.Reserved || queries >= batch.query_count || _timestamps.size() == UINT32_MAX) return false;
                const auto& declared = batch.queries[queries++];
                if (declared.reserved || declared.pool != wire.Pool || declared.slot != wire.Slot) return false;
                auto* pool = ResolveHandle(owner, wire.Pool);
                if (!pool || wire.Slot >= pool->Storage->Slots.size()) return false;
                if (raster)
                    raster->WriteTimestamp(rasterOps, uint32_t(_timestamps.size()));
                else
                    append(Timestamp{uint32_t(_timestamps.size())});
                _timestamps.push_back({pool->Storage, wire.Slot});
                break;
            }
            case Opcode::WriteBufferBytes: {
                WireWriteBuffer wire{};
                if (!Read(bytes, wire)) return false;
                auto target = ResolveHandle(owner, wire.Id);
                if (!target || !(target->Usage & RN_BUFFER_COPY_DST) || !BufferContainsRange(*target, wire.Offset, wire.Size) ||
                    wire.UploadOffset > uploads.size() || wire.Size > uploads.size() - wire.UploadOffset) {
                    return false;
                }
                auto pixels = uploads.subspan(wire.UploadOffset, wire.Size);
                if (IsReadbackBuffer(*target)) frame.AddInline(target, wire.Offset, {pixels.begin(), pixels.end()});
                append(WriteBuffer{target, wire.Offset, pixels});
                break;
            }
            case Opcode::CopyBufferBytes: {
                struct Wire {
                    Header Head;
                    rn_buffer* Source;
                    rn_buffer* Destination;
                    uint64_t SrcOffset;
                    uint64_t DstOffset;
                    uint64_t Size;
                } wire{};
                if (!Read(bytes, wire)) return false;
                auto src = ResolveHandle(owner, wire.Source);
                auto dst = ResolveHandle(owner, wire.Destination);
                if (!src || !dst || !(src->Usage & RN_BUFFER_COPY_SRC) || !(dst->Usage & RN_BUFFER_COPY_DST) ||
                    !BufferContainsRange(*src, wire.SrcOffset, wire.Size) || !BufferContainsRange(*dst, wire.DstOffset, wire.Size) ||
                    (src == dst && wire.SrcOffset < wire.DstOffset + wire.Size && wire.DstOffset < wire.SrcOffset + wire.Size)) {
                    return false;
                }
                auto& copy = append(CopyBuffer{src, dst, wire.SrcOffset, wire.DstOffset, wire.Size, 0});
                if (IsReadbackBuffer(*dst) &&
                    !frame.Reserve(dst, wire.DstOffset, wire.Size, 1, wire.Size, std::max<uint64_t>(1, caps.Limits.BufferCopyOffsetAlignment), copy.StagingOffset)) {
                    return false;
                }
                break;
            }
            case Opcode::BufferToTexture:
            case Opcode::TextureToBuffer: {
                struct Wire {
                    Header Head;
                    WireRegion Image;
                    rn_buffer* Buffer;
                    uint64_t Offset;
                    uint64_t Pitch;
                } wire{};
                if (!Read(bytes, wire) || !resolve(wire.Image, region)) return false;
                const bool toImage = header.Op == Opcode::BufferToTexture;
                auto buffer = ResolveHandle(owner, wire.Buffer);
                const auto& image = region.Texture->Desc;
                const uint64_t row = uint64_t(region.Area.Width) * radray::gpu::GetTextureFormatBytesPerPixel(image.Format);
                if (!buffer || !(buffer->Usage & (toImage ? RN_BUFFER_COPY_SRC : RN_BUFFER_COPY_DST)) ||
                    (!toImage && !(image.Usage & radray::gpu::TextureUse::CopySource)) || wire.Pitch > UINT32_MAX || wire.Pitch < row ||
                    (!toImage && wire.Pitch != row) || !BufferContainsRange(*buffer, wire.Offset, wire.Pitch * (region.Area.Height - 1) + row) ||
                    (radray::gpu::IsDepthStencilFormat(image.Format) &&
                     (toImage || !region.Full || (radray::gpu::GetTextureFormatAspects(image.Format) & radray::gpu::TextureAspect::Stencil)))) {
                    return false;
                }
                auto& transfer = append(TextureBuffer{region, buffer, wire.Offset, wire.Pitch, 0, 0, toImage, false});
                auto& desc = transfer.Image.Texture->Desc;
                const auto& area = transfer.Image.Area;
                const uint64_t minimum = radray::gpu::IsDepthStencilFormat(desc.Format) ? 4u : 1u;
                const uint64_t texel = radray::gpu::GetTextureFormatBytesPerPixel(desc.Format);
                const uint64_t alignment = std::lcm(texel, std::max<uint64_t>(minimum, caps.Limits.TextureDataPitchAlignment));
                const uint64_t placement = std::lcm(texel, std::max<uint64_t>(minimum, caps.Limits.TextureDataPlacementAlignment));
                const uint64_t pitch = (row + alignment - 1) / alignment * alignment;
                if (pitch > UINT32_MAX) return false;
                transfer.AlignedPitch = uint32_t(pitch);
                transfer.Direct = transfer.Offset % placement == 0 && transfer.Pitch % alignment == 0 &&
                                  BufferContainsRange(*transfer.Buffer, transfer.Offset, transfer.Pitch * area.Height);
                if (IsReadbackBuffer(*transfer.Buffer) &&
                    !frame.Reserve(transfer.Buffer, transfer.Offset, row, area.Height, pitch, placement, transfer.StagingOffset)) {
                    return false;
                }
                break;
            }
            case Opcode::BeginWorldDraws:
                if (bytes.size() != sizeof(Header)) return false;
                collecting = true;
                drawMetadata = {};
                break;
            case Opcode::BeginWorldFrame:
                if (worldMain || !(worldMain = RasterPassPlan::Decode(memory, bytes, owner, maxColors, true))) return false;
                mainTarget = bytes;
                worldAttachments = {};
                worldView = nullptr;
                vanillaEvents = false;
                worldBegin = ops.size();
                break;
            case Opcode::WorldRenderEvent: {
                struct Wire { Header Cmd; WorldEvent Window; } event{};
                if (!worldMain || !Read(bytes, event)) return false;
                if (!vanillaEvents) {
                    if (collecting || ops.size() != worldBegin || event.Window.First != 1 || event.Window.Last != 0 ||
                        !std::ranges::any_of(worldRenderer.Passes, &ScriptableRenderPass::RecordedVanilla)) return false;
                    vanillaEvents = true;
                } else if (event.Window.First > event.Window.Last) return false;
                if (collecting) worldItems.push_back({OrderedWorldDrawRef::Kind::Event, bytes, {}});
                else append(event.Window);
                break;
            }
            case Opcode::SetWorldView: {
                if (!worldMain || worldView || bytes.size() != sizeof(Header) + sizeof(rn_world_state)) return false;
                auto* state = FrameArray<rn_world_state>(memory, 1).data();
                std::memcpy(state, bytes.data() + sizeof(Header), sizeof(*state));
                worldView = state;
                break;
            }
            case Opcode::BindWorldAttachment: {
                struct Wire { Header Cmd; uint32_t Role, Reserved; rn_texture* Texture; } wire{};
                if (!worldMain || !Read(bytes, wire) || wire.Reserved || wire.Role >= worldAttachments.size() || worldAttachments[wire.Role]) return false;
                auto* texture = ResolveHandle(owner, wire.Texture);
                const bool depth = wire.Role >= 5 && wire.Role <= 7;
                if (!texture || !(texture->Flags & RN_TEXTURE_ATTACHMENT) || texture->Desc.ArrayLayers != 1 ||
                    radray::gpu::IsDepthStencilFormat(texture->Desc.Format) != depth) return false;
                worldAttachments[wire.Role] = texture;
                break;
            }
            case Opcode::ExecuteWorldFrame: {
                if (!worldMain || bytes.size() != sizeof(Header)) return false;
                auto frame = ScheduleWorldFrame(*worldMain, std::span{ops}.subspan(worldBegin), worldRenderer, _slot.GetScratchMemoryResource(), memory);
                frame.Attachments = worldAttachments;
                frame.View = worldView;
                ops.resize(worldBegin);
                append(frame);
                worldMain = nullptr;
                break;
            }
            case Opcode::SetWorldDrawMetadata: {
                if (!collecting || bytes.size() < 16) return false;
                std::memcpy(&drawMetadata.Queue, bytes.data() + 8, sizeof(uint32_t));
                std::memcpy(&drawMetadata.LayerMask, bytes.data() + 12, sizeof(uint32_t));
                if (!ReadWorldTags(bytes.subspan(16), memory, shaders, drawMetadata.Tags)) return false;
                break;
            }
            case Opcode::SetWorldDrawOrigin: {
                if (!collecting || bytes.size() != 16) return false;
                uint64_t origin;
                std::memcpy(&origin, bytes.data() + 8, sizeof(origin));
                if (origin > uint32_t(WorldDrawOrigin::Custom)) return false;
                drawMetadata.Origin = WorldDrawOrigin(origin);
                break;
            }
            case Opcode::EndWorldDraws:
                if (!collecting || bytes.size() != sizeof(Header)) return false;
                streams.push_back({FreezeFrameArray(memory, worldItems)});
                worldItems.clear();
                collecting = false;
                break;
            case Opcode::ExecuteWorldPipeline: {
                WorldPassFilter fields{};
                if (bytes.size() < sizeof(wire::Pass) + sizeof(fields)) return false;
                std::memcpy(&fields, bytes.last(sizeof(fields)).data(), sizeof(fields));
                const uint64_t tagBytes = (uint64_t(fields.Required) + fields.Excluded) * sizeof(radray::MaterialTag);
                if (fields.Stream >= streams.size() || fields.FirstQueue > fields.LastQueue ||
                    tagBytes > bytes.size() - sizeof(fields) - sizeof(wire::Pass)) return false;
                const auto targetBytes = bytes.size() - sizeof(fields) - size_t(tagBytes);
                const auto tags = bytes.subspan(targetBytes, size_t(tagBytes));
                FilteringSettings filter{fields.FirstQueue, fields.LastQueue, fields.LayerMask};
                if (!ReadWorldTags(tags.first(size_t(fields.Required) * 8), memory, shaders, filter.RequiredTags) ||
                    !ReadWorldTags(tags.subspan(size_t(fields.Required) * 8), memory, shaders, filter.ExcludedTags)) return false;
                auto* first = RasterPassPlan::Decode(memory, bytes.first(targetBytes), owner, maxColors, true);
                if (!first || worldRenderer.Passes.empty()) return false;
                flushClears(worldMain ? nullptr : first);
                const bool initialClear = !worldMain && worldRenderer.Passes.front().Image.has_value();
                auto passes = FrameArray<ExecuteWorldPipeline::Pass>(memory, worldRenderer.Passes.size() + size_t(initialClear));
                size_t i = 0;
                if (initialClear) passes[i++].Draw = first;
                std::pmr::vector<VanillaStep> parts(&_slot.GetScratchMemoryResource());
                for (const auto& pass : worldRenderer.Passes) {
                    if (pass.Image) {
                        passes[i++].Image = &*pass.Image;
                        continue;
                    }
                    const bool useMain = worldMain && pass.LightMode.starts_with("raynium:urp_");
                    auto* target = useMain ? RasterPassPlan::Decode(memory, mainTarget, owner, maxColors, true) :
                                   i == 0 ? first : RasterPassPlan::Decode(memory, bytes.first(targetBytes), owner, maxColors, true);
                    if (!target) return false;
                    if (useMain || (vanillaEvents && !pass.RecordedVanilla) || (i != 0 && (!worldMain || !pass.LightMode.empty()))) target->LoadAttachments();
                    const auto selection = pass.Filter();
                    for (auto item : streams[fields.Stream].OrderedItems) {
                        if (item.Type == OrderedWorldDrawRef::Kind::Event) {
                            if (!vanillaEvents) return false;
                            if (pass.RecordedVanilla) {
                                WorldEvent event{};
                                std::memcpy(&event, item.Record.data() + sizeof(Header), sizeof(event));
                                target->Finish(memory, rasterOps);
                                rasterOps.clear();
                                parts.push_back({target, {}});
                                parts.push_back({nullptr, event});
                                target = RasterPassPlan::Decode(memory, bytes.first(targetBytes), owner, maxColors, true);
                                if (!target) return false;
                                target->LoadAttachments();
                            }
                            continue;
                        }
                        const MaterialArchetype* material{};
                        ImmediatePipeline* program{};
                        if (pass.LightMode.starts_with("raynium:urp_") && item.Metadata.Origin != WorldDrawOrigin::Native &&
                            item.Type != OrderedWorldDrawRef::Kind::Terrain) {
                            if (item.Metadata.Origin == WorldDrawOrigin::Custom) continue;
                            auto alternatives = item.Alternatives;
                            while (!alternatives.empty()) {
                                Header stage{};
                                std::memcpy(&stage, alternatives.data(), sizeof(stage));
                                item.Record = alternatives.first(stage.Size);
                                if (!ReadWorldMaterial(item, owner, shaders, material, program) || !program) return false;
                                if (program->LightMode() == pass.LightMode) break;
                                program = nullptr;
                                alternatives = alternatives.subspan(stage.Size);
                            }
                            if (!program) continue;
                        } else if (!ReadWorldMaterial(item, owner, shaders, material, program)) return false;
                        const auto* materialTags = material ? &material->Tags : nullptr;
                        if (!filter.Matches(item.Metadata, materialTags) || !selection.Matches(item.Metadata, materialTags)) continue;
                        if (program) {
                            program = program->SelectWorldMode(pass.LightMode, item.Metadata.Origin);
                            if (!program) continue;
                        } else if (!pass.LightMode.empty()) {
                            wire::Terrain terrainDraw;
                            if (item.Type != OrderedWorldDrawRef::Kind::Terrain || item.Record.size() < sizeof(terrainDraw)) return false;
                            std::memcpy(&terrainDraw, item.Record.data(), sizeof(terrainDraw));
                            constexpr std::string_view terrainModes[]{"raynium:vanilla_forward", "raynium:vanilla_forward", "raynium:vanilla_forward",
                                                                      "raynium:oit_bounds", "raynium:oit_transmittance", "raynium:oit_accumulate"};
                            if (terrainDraw.Stage >= std::size(terrainModes)) return false;
                            if (pass.LightMode != terrainModes[terrainDraw.Stage]) continue;
                        }
                        if (!decodeDraw(*target, item, program)) return false;
                    }
                    target->Finish(memory, rasterOps);
                    rasterOps.clear();
                    if (pass.RecordedVanilla && !parts.empty()) parts.push_back({target, {}});
                    passes[i++].Draw = target;
                }
                append(ExecuteWorldPipeline{streams[fields.Stream], passes, &memory, FreezeFrameArray(memory, parts)});
                break;
            }
            case Opcode::WorldDrawAlternative:
            case Opcode::WorldInstancedAlternative: {
                if (!collecting || worldItems.empty() || bytes.size() < sizeof(wire::Draw)) return false;
                auto& base = worldItems.back();
                const auto expected = header.Op == Opcode::WorldDrawAlternative ? OrderedWorldDrawRef::Kind::Immediate : OrderedWorldDrawRef::Kind::Instanced;
                if (base.Type != expected || (base.Metadata.Origin != WorldDrawOrigin::Vanilla && base.Metadata.Origin != WorldDrawOrigin::OverriddenVanilla)) return false;
                const auto* first = base.Record.data() + base.Record.size();
                if (first + base.Alternatives.size() != bytes.data()) return false;
                base.Alternatives = {first, base.Alternatives.size() + bytes.size()};
                break;
            }
            case Opcode::Draw:
            case Opcode::InstancedGeometry:
            case Opcode::RetainedTerrain: {
                using Kind = OrderedWorldDrawRef::Kind;
                const OrderedWorldDrawRef item{header.Op == Opcode::Draw ? Kind::Immediate :
                                               header.Op == Opcode::RetainedTerrain ? Kind::Terrain : Kind::Instanced, bytes, drawMetadata};
                if (collecting) worldItems.push_back(item);
                else if (!raster || !decodeDraw(*raster, item)) return false;
                break;
            }
            case Opcode::BeginPass:
                raster = RasterPassPlan::Decode(memory, bytes, owner, maxColors);
                if (!raster) return false;
                // A selected world renderer can omit this auxiliary raster pass while retaining the preceding clears.
                flushClears(worldMain ? nullptr : raster);
                ops.emplace_back(raster);
                break;
            case Opcode::EndPass:
                if (!raster || bytes.size() != sizeof(Header)) return false;
                raster->Finish(memory, rasterOps);
                rasterOps.clear();
                raster = nullptr;
                break;
            default: return false;
        }
    }
    flushClears();
    _commands = FreezeFrameArray(memory, ops);
    _geometryIndirectArgs = _args;
    return !raster && !collecting && !worldMain && hasBlit == (batch.surface != nullptr) && captures == batch.capture_count && queries == batch.query_count &&
           frame.Prepare(device) && timestamps.Prepare(device, _slot.GetQueue(), _timestamps);
}

void FrameTapePlan::ReplayTextureBuffer(
    radray::RDGBuilder& graph,
    FrameTextureImports& imports,
    const FrameReadbacks& readbacks,
    const TextureBuffer& op) {
    auto texture = imports.Import(op.Image.Texture, op.ToImage && op.Image.Full);
    const auto& region = op.Image.Area;
    const uint64_t row = uint64_t(region.Width) * radray::gpu::GetTextureFormatBytesPerPixel(op.Image.Texture->Desc.Format);
    const bool host = IsReadbackBuffer(*op.Buffer);
    if (op.ToImage && !op.Direct && IsHostVisibleBuffer(*op.Buffer)) {
        const auto length = (region.Height - 1) * op.Pitch + row;
        graph.UploadTexture(
            texture,
            region,
            radray::RDGTextureUploadSource::BorrowedBytes({op.Buffer->Mapped + op.Offset, size_t(length)}, uint32_t(op.Pitch)));
        if (op.Image.Texture->Texture) graph.MarkOutput(texture);
        return;
    }
    auto real = host ? readbacks.Import(graph) : ImportBuffer(*op.Buffer, graph);
    const bool intermediate = !host && !op.Direct;
    auto buffer = intermediate
                      ? graph.CreateBuffer({
                            .Size = uint64_t(op.AlignedPitch) * region.Height,
                            .Usage = radray::gpu::BufferUse::CopySource | radray::gpu::BufferUse::CopyDestination,
                        })
                      : real;
    const uint64_t offset = host ? op.StagingOffset : intermediate ? 0
                                                                   : op.Offset;
    const uint32_t pitch = host || intermediate ? op.AlignedPitch : uint32_t(op.Pitch);
    if (op.ToImage && intermediate) {
        for (uint32_t y = 0; y < region.Height; ++y) CopyBytes(graph, real, op.Offset + y * op.Pitch, buffer, uint64_t(y) * pitch, row);
    }
    struct Transfer {
        radray::RDGTextureHandle Texture;
        radray::RDGBufferHandle Buffer;
        radray::gpu::TextureRegion2D Region;
        uint64_t Offset;
        uint32_t Pitch;
        bool ToImage;
        bool Depth;
        radray::gpu::Texture* Image{};
    };
    auto pass = graph.AddCopyPass(
        "Raynium texture-buffer copy",
        Transfer{texture, buffer, region, offset, pitch, op.ToImage, radray::gpu::IsDepthStencilFormat(op.Image.Texture->Desc.Format)},
        +[](const Transfer& copy, radray::RDGCopyPassContext& ctx) noexcept {
            const auto slice = ctx.ResolveBuffer(copy.Buffer);
            auto& cmd = ctx.GetCommandBuffer();
            const auto address = slice.Offset + copy.Offset;
            if (copy.ToImage) return cmd.CopyBufferToTextureRegion({slice.Buffer.Get(), copy.Image, {address, copy.Pitch, copy.Region}});
            if (copy.Depth) {
                cmd.CopyTextureToBuffer(
                    slice.Buffer.Get(),
                    address,
                    copy.Image,
                    {copy.Region.ArrayLayer, 1, copy.Region.MipLevel, 1, radray::gpu::TextureAspect::Depth});
                return cmd.IsValid();
            }
            return cmd.CopyTextureToBufferRegion({copy.Image, slice.Buffer.Get(), {copy.Region, address, copy.Pitch}});
        },
        +[](Transfer& copy, radray::RDGPrepareContext& ctx) noexcept {
            copy.Image = &ctx.Resolve(copy.Texture);
            return true;
        });
    if (op.ToImage) {
        pass.ReadBuffer(buffer).WriteTexture(texture);
        if (op.Image.Texture->Texture) graph.MarkOutput(texture);
    } else {
        pass.ReadTexture(texture).WriteBuffer(buffer);
        if (intermediate) {
            for (uint32_t y = 0; y < region.Height; ++y) CopyBytes(graph, buffer, uint64_t(y) * pitch, real, op.Offset + y * op.Pitch, row);
        }
        graph.MarkOutput(real);
    }
}

void FrameTapePlan::Replay(
    radray::RDGBuilder& graph,
    FrameTextureImports& imports,
    radray::AsyncReadbackQueue& queue,
    const OutputPassResources* legacyOutput,
    SrpShaderLibrary& shaders,
    const FrameTimestamps& timestamps,
    const FrameReadbacks& readbacks,
    radray::RDGTextureHandle backBuffer) {
    for (auto& upload : _worldUploads) ImportGeometryUpload(upload, graph);

    radray::RDGBufferHandle instanceBuffer;
    if (!_instanceUploads.empty()) {
        instanceBuffer = graph.CreateDynamicBuffer(
            {.MaxSize = _instanceUploads.size(), .Usage = radray::gpu::BufferUse::Vertex, .Residency = StreamResidency(_instanceUploads.size())},
            radray::RDGUploadSource::BorrowedBytes(_instanceUploads));
    }
    radray::RDGBufferHandle geometryIndirectBuffer;
    if (!_geometryIndirectArgs.empty()) {
        const auto argBytes = std::as_bytes(std::span{_geometryIndirectArgs});
        geometryIndirectBuffer = graph.CreateDynamicBuffer(
            {.MaxSize = argBytes.size(), .Usage = radray::gpu::BufferUse::Indirect},
            radray::RDGUploadSource::BorrowedBytes(argBytes));
    }
    for (auto& view : _views) view.Import(graph, _backend);
    auto commands = _commands;
    std::span<TapeOp> following;
    std::optional<FrameBlackboard> worldImages;
    std::pmr::memory_resource* worldMemory{};
    while (!commands.empty() || worldImages) {
        if (commands.empty()) {
            worldImages.reset();
            imports.SetWorldView(nullptr);
            commands = following;
            continue;
        }
        const auto command = commands.front();
        commands = commands.subspan(1);
        if (const auto* world = command.Get<WorldFrame>()) {
            following = commands;
            commands = world->Steps;
            imports.SetWorldView(world->View);
            worldImages.emplace(graph, imports, *world->Main, &world->Attachments);
            worldMemory = world->Memory;
        } else if (auto image = command.Get<ImageStep>()) {
            AddWorldImagePass(graph, *worldImages, shaders, *image->Pass, *worldMemory);
        } else if (auto* clear = command.Get<Clear>()) {
            const auto& target = clear->Target;
            auto handle = imports.Import(
                target.Texture,
                target.Full && !(radray::gpu::GetTextureFormatAspects(target.Texture->Desc.Format) & radray::gpu::TextureAspect::Stencil));
            const auto& r = target.Area;
            const bool depth = radray::gpu::IsDepthStencilFormat(target.Texture->Desc.Format);
            const radray::RDGAttachmentSlice slice{r.MipLevel, r.ArrayLayer, 1};
            std::optional<radray::Rect> rect;
            if (!target.Full) rect = radray::Rect{int32_t(r.X), int32_t(r.Y), r.Width, r.Height};
            if (depth)
                graph.AddClearDepthStencil(handle, {clear->Value.Value[0], 0}, slice, true, false, rect);
            else
                graph.AddClearColor(handle, clear->Value, slice, rect);
            if (target.Texture->Texture) graph.MarkOutput(handle);
        } else if (auto* read = command.Get<Capture>()) {
            auto handle = imports.Import(read->Source.Texture);
            if (!queue.EnqueueReserved(graph, read->Id, handle, read->Source.Area)) {
                RADRAY_ABORT("Reserved capture readback failed to enqueue");
            }
        } else if (auto* upload = command.Get<Upload>()) {
            auto handle = imports.Import(upload->Target.Texture, upload->Target.Full);
            graph.UploadTexture(handle, upload->Target.Area, radray::RDGTextureUploadSource::BorrowedBytes(upload->Pixels, upload->Pitch));
            if (upload->Target.Texture->Texture) graph.MarkOutput(handle);
        } else if (auto* write = command.Get<WriteBuffer>()) {
            if (!IsReadbackBuffer(*write->Target)) {
                auto dst = ImportBuffer(*write->Target, graph);
                graph.UploadBuffer(dst, write->Offset, radray::RDGUploadSource::BorrowedBytes(write->Borrowed));
                graph.MarkOutput(dst);
            }
        } else if (auto* copy = command.Get<CopyBuffer>()) {
            auto src = ImportBuffer(*copy->Source, graph);
            const bool toHost = IsReadbackBuffer(*copy->Destination);
            auto dst = toHost ? readbacks.Import(graph) : ImportBuffer(*copy->Destination, graph);
            if (copy->Source == copy->Destination) {
                auto temp = graph.CreateBuffer({
                    .Size = copy->Size,
                    .Usage = radray::gpu::BufferUse::CopySource | radray::gpu::BufferUse::CopyDestination,
                });
                CopyBytes(graph, src, copy->SrcOffset, temp, 0, copy->Size);
                CopyBytes(graph, temp, 0, dst, copy->DstOffset, copy->Size);
            } else {
                CopyBytes(graph, src, copy->SrcOffset, dst, toHost ? copy->StagingOffset : copy->DstOffset, copy->Size);
            }
            graph.MarkOutput(dst);
        } else if (auto* image = command.Get<TextureBuffer>()) {
            ReplayTextureBuffer(graph, imports, readbacks, *image);
        } else if (auto* raster = command.Get<RasterPassPlan>()) {
            raster->Replay(graph, imports, timestamps, instanceBuffer, geometryIndirectBuffer);
        } else if (auto* world = command.Get<ExecuteWorldPipeline>()) {
            FrameBlackboard images(graph, imports, *world->Passes.front().Draw);
            for (const auto& pass : world->Passes) {
                if (pass.Draw) pass.Draw->Replay(graph, imports, timestamps, instanceBuffer, geometryIndirectBuffer);
                else AddWorldImagePass(graph, images, shaders, *pass.Image, *world->Memory);
            }
        } else if (auto timestamp = command.Get<Timestamp>()) {
            timestamps.Write(graph, timestamp->PhysicalIndex);
        } else if (auto* material = command.Get<DataDrivenBlitPass>()) {
            material->AddPass(graph, imports, shaders);
        } else if (auto* blit = command.Get<Blit>()) {
            if (backBuffer.IsValid()) {
                const auto& r = blit->Source.Area;
                const auto source = imports.Import(blit->Source.Texture);
                const auto desc = graph.GetTextureDescriptor(backBuffer);
                OutputPassResources::AddPass(graph, shaders, legacyOutput, source, backBuffer, std::min(r.Width, desc->Width), std::min(r.Height, desc->Height), r.MipLevel, true);
            }
        } else {
            const auto& imageCopy = *command.Get<Copy>();
            auto src = imports.Import(imageCopy.Source.Texture);
            auto dst = imports.Import(imageCopy.Destination.Texture, imageCopy.Destination.Full);
            const auto& r = imageCopy.Source.Area;
            if (imageCopy.Source.Texture == imageCopy.Destination.Texture) {
                // RDG tracks copy states for the entire resource; take a snapshot before switching it to destination.
                auto temp = graph.CreateTexture({
                    .Dim = radray::gpu::TextureDimension::Dim2D,
                    .Width = r.Width,
                    .Height = r.Height,
                    .DepthOrArraySize = 1,
                    .MipLevels = 1,
                    .SampleCount = 1,
                    .Format = imageCopy.Source.Texture->Desc.Format,
                    .Usage = radray::gpu::TextureUse::CopySource | radray::gpu::TextureUse::CopyDestination,
                });
                const radray::gpu::TextureRegion2D origin{0, 0, 0, 0, r.Width, r.Height};
                CopyRegion(graph, src, r, temp, origin);
                CopyRegion(graph, temp, origin, dst, imageCopy.Destination.Area);
            } else {
                CopyRegion(graph, src, r, dst, imageCopy.Destination.Area);
            }
            if (imageCopy.Destination.Texture->Texture) graph.MarkOutput(dst);
        }
    }
}
}  // namespace raynium
