#include "tape/command_tape.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <numeric>
#include <optional>
#include <utility>

#include <radray/logger.h>
#include <radray/profiler.h>
#include "tape/output_pass.h"
#include "pipeline/raster_records.h"

namespace luciora {
bool TapeCompiler::HasOffscreenCommands() const noexcept { return _hasOffscreenCommands; }

bool TapeCompiler::HasBlit() const noexcept { return _hasBlit; }

const CompiledWorldFrame& FrameTapePlan::WorldFrame() const noexcept { return _frame; }

namespace {
enum class Opcode : uint32_t {
    Nop = 0,
    ClearColor = 1,
    ClearDepth,
    ClearStencil,
    UploadTexture = 4,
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
    SetViewport = 20,  // Opcodes 17-19 are retired.
    BeginTiledPass,
    NextTiledStage,
    EndTiledPass,
    CompositeUi,
    Phase,
    Scene,
    Domain,
    BeginCanvas
};

struct Header {
    Opcode Op;
    uint32_t Size;
};

struct WireRegion {
    luciora_gpu_texture* Id;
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

struct WireUpload {
    Header Head;
    WireRegion Target;
    uint32_t Pitch;
    uint32_t Reserved;
    uint64_t Offset;
};

struct WireWriteBuffer {
    Header Head;
    luciora_gpu_buffer* Id;
    uint64_t Offset;
    uint64_t Size;
    uint64_t UploadOffset;
};

struct WireBlit {
    Header Head;
    luciora_gpu_texture* Texture;
    uint32_t Mip;
    uint32_t Reserved;
};

struct WireCopy {
    Header Head;
    WireRegion Source;
    WireRegion Destination;
};

static_assert(sizeof(WireClear) == 56 && sizeof(WireUpload) == 56 && sizeof(WireCopy) == 72);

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
    uint64_t size,
    uint32_t rowCount = 1,
    uint64_t srcPitch = 0,
    uint64_t dstPitch = 0) {
    struct Pass {
        radray::RDGBufferHandle Src;
        radray::RDGBufferHandle Dst;
        uint64_t SrcOffset;
        uint64_t DstOffset;
        uint64_t Size;
        uint64_t SrcPitch;
        uint64_t DstPitch;
        uint32_t RowCount;
    };
    graph.AddCopyPass(
             "Luciora buffer copy",
             Pass{source, destination, srcOffset, dstOffset, size, srcPitch, dstPitch, rowCount},
             +[](const Pass& pass, radray::RDGCopyPassContext& ctx) noexcept {
                 const auto from = ctx.ResolveBuffer(pass.Src);
                 const auto to = ctx.ResolveBuffer(pass.Dst);
                 auto& cmd = ctx.GetCommandBuffer();
                 for (uint32_t row = 0; row < pass.RowCount; ++row) {
                     cmd.CopyBufferToBuffer(to.Buffer.Get(), to.Offset + pass.DstOffset + row * pass.DstPitch,
                                            from.Buffer.Get(), from.Offset + pass.SrcOffset + row * pass.SrcPitch, pass.Size);
                 }
                 return cmd.IsValid();
             })
        .ReadBuffer(source)
        .WriteBuffer(destination);
}

}  // namespace

TapeCompiler::TapeCompiler(radray::FrameSlot& slot)
    : _slot(slot), _recordsUpstream(_recordsHeap) {}

TapeCompiler::~TapeCompiler() noexcept {
    _records.reset();
    if (_recordsBuffer) _recordsHeap.deallocate(_recordsBuffer, _recordsCapacity, alignof(std::max_align_t));
}

void TapeCompiler::Reset() {
    RADRAY_PROFILE_SCOPE_N("Luciora.TapeCompiler.Reset");
    static_cast<FrameTapePlan&>(*this) = {};
    _hasBlit = _hasOffscreenCommands = false;
    RADRAY_PROFILE_PLOT("Luciora.TapeCompiler.OverflowBytes", double(_recordsUpstream.Bytes));
    constexpr size_t kMaxRecordsCapacity = 4 * 1024 * 1024;
    constexpr size_t kCapacityGranularity = 64 * 1024;
    if (_recordsUpstream.Calls > 0 && _recordsBuffer && _recordsCapacity < kMaxRecordsCapacity) {
        const uint64_t overflow = _recordsUpstream.Bytes;
        const uint64_t needed = overflow > kMaxRecordsCapacity - _recordsCapacity
                                    ? kMaxRecordsCapacity
                                    : uint64_t{_recordsCapacity} + overflow;
        const size_t aligned = static_cast<size_t>(std::min<uint64_t>(
            kMaxRecordsCapacity,
            ((needed + kCapacityGranularity - 1) / kCapacityGranularity) * kCapacityGranularity));
        if (aligned > _recordsCapacity) {
            _records.reset();
            _recordsHeap.deallocate(_recordsBuffer, _recordsCapacity, alignof(std::max_align_t));
            _recordsBuffer = nullptr;
            _recordsCapacity = aligned;
        } else if (_records) {
            _records->release();
        }
    } else if (_records) {
        _records->release();
    }
    _recordsUpstream.Calls = 0;
    _recordsUpstream.Bytes = 0;
}

void FrameTapePlan::Measure(luciora_gpu_frame_metrics& metrics) const {
    metrics.terrain_upload_bytes += _terrainIndexUpload;
    metrics.scene_upload_bytes += _instanceUploads.size();
    if (_frame.Scene && _frame.Scene->DepthViews() && Pipeline->Mode() == CanvasMode::LinearHdrReactive) {
        for (auto* batch : _frame.Rigid) {
            if (batch->Capabilities & LUCIORA_CAP_VERTEX_POSITION_KNOWN) {
                metrics.depth_calls += _frame.Scene->DepthViews();
                metrics.depth_records += _frame.Scene->DepthViews();
            }
        }
    }
    MeasureCommands(_commands, metrics);
    for (uint32_t layer = 0u; layer < 2u; ++layer) {
        if ((_frame.SynthesizedTerrainMask & (1u << layer)) != 0u && _frame.Terrain[layer]) {
            _frame.Terrain[layer]->Measure(metrics);
        }
    }
}

void FrameTapePlan::MeasureCommands(std::span<const TapeOp> commands, luciora_gpu_frame_metrics& metrics) {
    for (const auto& command : commands) {
        if (const auto* raster = command.Get<RasterPassPlan>())
            raster->Measure(metrics);
        else if (const auto* tiled = command.Get<TiledRasterPlan>()) {
            for (auto* stage : tiled->Stages) stage->Measure(metrics);
        } else if (const auto* upload = command.Get<Upload>())
            metrics.texture_upload_bytes += upload->Pixels.size();
        else if (const auto* write = command.Get<WriteBuffer>())
            metrics.scene_upload_bytes += write->Borrowed.size();
    }
}

bool TapeCompiler::Compile(
    const luciora_gpu_batch_desc& batch,
    luciora_gpu_renderer* owner,
    LuisaShaderRuntime& luisa,
    const StaticGeometryRegistry& staticGeometry,
    VisibleScene& terrain,
    FrameReadbacks& frame,
    FrameTimestamps& timestamps) {
    RADRAY_PROFILE_SCOPE_N("Luciora.TapeCompiler.Compile");
    auto& device = _slot.GetDevice();
    const auto& caps = luisa.Caps();
    if (!_records) {
        _recordsBuffer = _recordsHeap.allocate(_recordsCapacity, alignof(std::max_align_t));
        _records.emplace(_recordsBuffer, _recordsCapacity, &_recordsUpstream);
    }
    auto& memory = *_records;
    std::pmr::vector<TimestampTarget> timestampTargets(&_slot.GetScratchMemoryResource());
    std::pmr::vector<TapeOp> ops(&_slot.GetScratchMemoryResource());
    std::pmr::vector<RasterOp> rasterOps(&_slot.GetScratchMemoryResource());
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
    const uint32_t maxColors = caps.MaxColorAttachments;
    if (batch.struct_size != sizeof(batch) || (batch.flags & ~LUCIORA_GPU_BATCH_MEASURE) || batch.reserved || batch.query_reserved ||
        (batch.command_bytes && !batch.commands) || (batch.upload_bytes && !batch.uploads) ||
        (batch.query_count && !batch.queries) ||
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
    uint32_t queries = 0;
    constexpr std::string_view kPhaseNames[]{"PreWorld.Raster", "World.Raster", "PostWorld.Raster"};
    constexpr std::string_view kTiledNames[]{"PreWorld.Tiled", "World.Tiled", "PostWorld.Tiled"};
    uint32_t phase = 0;
    if (!Pipeline) return false;
    auto& canvas = _frame.Canvas;
    auto& world = _frame.Scene;
    std::pmr::vector<WorldNode> nodes(&_slot.GetScratchMemoryResource());
    std::pmr::vector<const InstanceBatch*> rigid(&_slot.GetScratchMemoryResource()), particles(&_slot.GetScratchMemoryResource());
    struct WorldTiledPassSummary {
        size_t FirstTexture{};
        size_t TextureCount{};
        bool HasDepth{};
    };
    std::pmr::vector<WorldTiledPassSummary> worldTiledPasses(&_slot.GetScratchMemoryResource());
    std::pmr::vector<const luciora_gpu_texture*> worldTiledTextures(&_slot.GetScratchMemoryResource());
    bool recordedWorld = false;
    bool hasViewport = false;
    WorldDraw mark{};
    RasterPassPlan* raster = nullptr;
    TiledRasterPlan* tiled = nullptr;
    const RasterPassTargets* worldDepthTargets = nullptr;
    radray::Rect worldDepthArea{};
    bool worldDepthLocked = false;
    size_t stageIndex = 0;
    while (!commands.empty()) {
        Header header{};
        if (commands.size() < sizeof(header)) return false;
        std::memcpy(&header, commands.data(), sizeof(header));
        if (header.Size < sizeof(header) || header.Size > commands.size() || header.Size % 8) return false;
        if (header.Op == Opcode::Nop) {
            commands = commands.subspan(header.Size);
            continue;
        }
        if (header.Op != Opcode::BlitToSurface) _hasOffscreenCommands = true;
        const auto bytes = commands.first(header.Size);
        commands = commands.subspan(header.Size);
        // Staging mappings can close while recording a raster pass. These are uploads to
        // newly allocated slices. Emit them after prior work but before the consuming pass.
        if (mark.Opcode && header.Op != Opcode::Draw) return false;
        if (raster && header.Op != Opcode::Domain && header.Op != Opcode::Draw && header.Op != Opcode::WriteBufferBytes &&
            header.Op != Opcode::WriteTimestamp && header.Op != Opcode::SetViewport &&
            (tiled ? (header.Op != Opcode::NextTiledStage && header.Op != Opcode::EndTiledPass) : header.Op != Opcode::EndPass)) {
            RADRAY_ERR_LOG("Unexpected opcode {} inside a raster pass, tiled={}", uint32_t(header.Op), tiled != nullptr);
            return false;
        }
        // Buffer-only transfers cannot observe or modify a pending texture clear.
        const bool bufferOnly = header.Op == Opcode::WriteBufferBytes || header.Op == Opcode::CopyBufferBytes;
        if (!bufferOnly && header.Op != Opcode::BeginPass && header.Op != Opcode::ClearColor && header.Op != Opcode::ClearDepth) {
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
            case Opcode::ClearStencil: {
                WireClear wire{};
                if (!Read(bytes, wire) || !resolve(wire.Target, region)) return false;
                const auto& desc = region.Texture->Desc;
                if (!(radray::gpu::GetTextureFormatAspects(desc.Format) & radray::gpu::TextureAspect::Stencil) ||
                    !(desc.Usage & radray::gpu::TextureUse::DepthStencilWrite) || !(wire.Value[0] >= 0 && wire.Value[0] <= 255)) return false;
                Clear clear{region, {}, true};
                clear.Value.Value[0] = wire.Value[0];
                append(clear);
                break;
            }
            case Opcode::CompositeUi: {
                struct WireUi {
                    Header Info;
                    luciora_gpu_texture* Mirror;
                    luciora_gpu_texture* Ui;
                };
                WireUi wire{};
                if (!Read(bytes, wire) || !ResolveHandle(owner, wire.Mirror) || !ResolveHandle(owner, wire.Ui) || wire.Mirror == wire.Ui ||
                    !(wire.Mirror->Flags & LUCIORA_GPU_TEXTURE_ATTACHMENT) || !(wire.Ui->Flags & LUCIORA_GPU_TEXTURE_ATTACHMENT) ||
                    wire.Ui->Desc.Format != radray::gpu::TextureFormat::RGBA8_UNORM || wire.Mirror->Desc.Width != wire.Ui->Desc.Width ||
                    wire.Mirror->Desc.Height != wire.Ui->Desc.Height || radray::gpu::IsDepthStencilFormat(wire.Mirror->Desc.Format)) return false;
                append(CompositeUi{wire.Mirror, wire.Ui});
                break;
            }
            case Opcode::SetViewport: {
                struct WireViewport {
                    Header Head;
                    radray::Rect Area;
                } wire{};
                if (!raster || !Read(bytes, wire) || wire.Area.X < 0 || wire.Area.Y < 0 || !wire.Area.Width || !wire.Area.Height) return false;
                auto* area = FrameArray<radray::Rect>(memory, 1).data();
                *area = wire.Area;
                hasViewport = true;
                rasterOps.emplace_back(area);
                if (phase == 1 && raster->IsClaimed()) {
                    nodes.push_back({.Pass = raster, .CommandIndex = ops.size(), .ClaimedCanvas = true, .HasViewport = true, .Viewport = wire.Area});
                }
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
            case Opcode::BlitToSurface: {
                WireBlit wire{};
                if (!Read(bytes, wire) || _hasBlit) return false;
                auto* entry = ResolveHandle(owner, wire.Texture);
                if (!entry || wire.Mip >= entry->Desc.MipLevels || entry->Desc.ArrayLayers != 1 ||
                    !(entry->Flags & LUCIORA_GPU_TEXTURE_READBACK) ||
                    radray::gpu::IsDepthStencilFormat(entry->Desc.Format) ||
                    radray::gpu::IsUintFormat(entry->Desc.Format) ||
                    radray::gpu::IsSintFormat(entry->Desc.Format)) {
                    return false;
                }
                _hasBlit = true;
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
                    luciora_gpu_query_pool* Pool;
                    uint32_t Slot;
                    uint32_t Reserved;
                } wire{};
                if (!Read(bytes, wire) || wire.Reserved || queries >= batch.query_count || timestampTargets.size() == UINT32_MAX) return false;
                const auto& declared = batch.queries[queries++];
                if (declared.reserved || declared.pool != wire.Pool || declared.slot != wire.Slot) return false;
                auto* pool = ResolveHandle(owner, wire.Pool);
                if (!pool || wire.Slot >= pool->Storage->Slots.size()) return false;
                const uint32_t physicalIndex = uint32_t(timestampTargets.size());
                if (raster) {
                    raster->WriteTimestamp(rasterOps, physicalIndex);
                    if (phase == 1 && raster->IsClaimed()) {
                        nodes.push_back({.Pass = raster, .CommandIndex = ops.size(), .ClaimedCanvas = true, .TimestampIndex = physicalIndex});
                    }
                } else {
                    append(Timestamp{physicalIndex});
                }
                timestampTargets.push_back({pool->Storage, wire.Slot});
                break;
            }
            case Opcode::WriteBufferBytes: {
                WireWriteBuffer wire{};
                if (!Read(bytes, wire)) return false;
                auto target = ResolveHandle(owner, wire.Id);
                if (!target || !(target->Usage & LUCIORA_GPU_BUFFER_COPY_DST) || !BufferContainsRange(*target, wire.Offset, wire.Size) ||
                    wire.UploadOffset > uploads.size() || wire.Size > uploads.size() - wire.UploadOffset) {
                    return false;
                }
                auto pixels = uploads.subspan(wire.UploadOffset, wire.Size);
                if (raster && IsReadbackBuffer(*target)) return false;
                if (IsReadbackBuffer(*target)) frame.AddInline(target, wire.Offset, {pixels.begin(), pixels.end()});
                append(WriteBuffer{target, wire.Offset, pixels});
                break;
            }
            case Opcode::CopyBufferBytes: {
                struct Wire {
                    Header Head;
                    luciora_gpu_buffer* Source;
                    luciora_gpu_buffer* Destination;
                    uint64_t SrcOffset;
                    uint64_t DstOffset;
                    uint64_t Size;
                } wire{};
                if (!Read(bytes, wire)) return false;
                auto src = ResolveHandle(owner, wire.Source);
                auto dst = ResolveHandle(owner, wire.Destination);
                if (!src || !dst || !(src->Usage & LUCIORA_GPU_BUFFER_COPY_SRC) || !(dst->Usage & LUCIORA_GPU_BUFFER_COPY_DST) ||
                    !BufferContainsRange(*src, wire.SrcOffset, wire.Size) || !BufferContainsRange(*dst, wire.DstOffset, wire.Size) ||
                    (src == dst && wire.SrcOffset < wire.DstOffset + wire.Size && wire.DstOffset < wire.SrcOffset + wire.Size)) {
                    return false;
                }
                auto& copy = append(CopyBuffer{src, dst, wire.SrcOffset, wire.DstOffset, wire.Size, 0});
                if (IsReadbackBuffer(*dst) &&
                    !frame.Reserve(dst, wire.DstOffset, wire.Size, 1, wire.Size, std::max<uint64_t>(1, caps.BufferCopyOffsetAlignment), copy.StagingOffset)) {
                    return false;
                }
                break;
            }
            case Opcode::BufferToTexture:
            case Opcode::TextureToBuffer: {
                struct Wire {
                    Header Head;
                    WireRegion Image;
                    luciora_gpu_buffer* Buffer;
                    uint64_t Offset;
                    uint64_t Pitch;
                } wire{};
                if (!Read(bytes, wire) || !resolve(wire.Image, region)) return false;
                const bool toImage = header.Op == Opcode::BufferToTexture;
                auto buffer = ResolveHandle(owner, wire.Buffer);
                const auto& image = region.Texture->Desc;
                const uint64_t row = uint64_t(region.Area.Width) * radray::gpu::GetTextureFormatBytesPerPixel(image.Format);
                if (!buffer || !(buffer->Usage & (toImage ? LUCIORA_GPU_BUFFER_COPY_SRC : LUCIORA_GPU_BUFFER_COPY_DST)) ||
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
                const uint64_t alignment = std::lcm(texel, std::max<uint64_t>(minimum, caps.TextureDataPitchAlignment));
                const uint64_t placement = std::lcm(texel, std::max<uint64_t>(minimum, caps.TextureDataPlacementAlignment));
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
            case Opcode::Phase: {
                struct Wire {
                    Header Cmd;
                    uint32_t Phase, Reserved;
                } marker{};
                if (!Read(bytes, marker) || marker.Reserved || marker.Phase > 2) return false;
                if (phase == 1) {
                    if (canvas.Claimable && marker.Phase != 2) return false;
                    _frame.End = ops.size();
                }
                if (marker.Phase == 1) {
                    if (recordedWorld) return false;
                    recordedWorld = true;
                    _frame.Begin = ops.size();
                }
                phase = marker.Phase;
                break;
            }
            case Opcode::Scene:
                if (world || phase != 1 || raster) return false;
                world = FrameArray<WorldRenderer>(memory, 1).data();
                if (!world->Capture(memory, bytes, terrain, owner, luisa)) return false;
                if (!Pipeline || (world->Ordered() && Pipeline->Translucency().Model != TransparencyModel::VanillaOrdered)) {
                    RADRAY_ERR_LOG("World pipeline rejected ordered terrain");
                    return false;
                }
                break;
            case Opcode::Domain:
                if (!raster || !Read(bytes, mark) || mark.Domain > 4 || mark.Reserved0 || mark.Reserved1 ||
                    (mark.Capabilities & ~4095u) || mark.Layer == 4 || mark.Layer > 7 ||
                    (mark.Semantic >> 16) != 0 || mark.AlphaMode() > 2 || !std::isfinite(mark.AlphaCutoff)) {
                    return false;
                }
                if (!mark.IsValidKind()) {
                    if (mark.RawKind() == 3u) {
                        RADRAY_ERR_LOG(
                            "Rejected retired ExternalTerrain semantic (raw={}); pure-vanilla terrain ownership is required",
                            mark.RawKind());
                    } else {
                        RADRAY_ERR_LOG("Rejected unsupported Domain semantic kind (raw={})", mark.RawKind());
                    }
                    return false;
                }
                // Phase 0.2 two-step ABI retirement: clear retired material-LUT capability before forwarding.
                mark.Capabilities &= ~LUCIORA_CAP_ATLAS_MATERIAL_LUT;
                if (!tiled && !rasterOps.empty() && !hasViewport) {
                    if (auto* next = raster->ContinueDomain(memory, mark.Domain, mark.Layer != 0)) {
                        raster->Finish(memory, rasterOps);
                        ops.emplace_back(raster);
                        rasterOps.clear();
                        raster = next;
                    }
                }
                raster->Domain(mark.Domain);
                break;
            case Opcode::Draw: {
                if (!raster) return false;
                const auto before = rasterOps.size();
                if ((mark.Layer & 3u) == 3 && (!world || phase != 1 || tiled || !world->Ordered())) {
                    RADRAY_ERR_LOG("Ordered terrain anchor outside classic world pass");
                    return false;
                }
                if (world && phase == 1 && mark.Layer && !tiled) {
                    if (!raster->AddManaged(memory, rasterOps, *world, mark, bytes, owner)) {
                        RADRAY_ERR_LOG("Invalid managed layer {}", mark.Layer);
                        return false;
                    }
                } else if (!raster->AddDraw(memory, rasterOps, bytes, owner, staticGeometry, _instanceUploads.size(), mark.Capabilities)) {
                    return false;
                }
                // The hand and GUI can follow the mirror resolve. Keep their metadata in
                // order without extending the world replay range or shadowing the hand.
                if ((phase == 1 || (phase == 2 && mark.Opcode && mark.Domain >= LUCIORA_VIEW_MODEL)) && rasterOps.size() > before) {
                    const auto& op = rasterOps.back();
                    auto* managed = op.Get<ManagedTerrain>();
                    auto* draw = op.Get<ImmediateDraw>();
                    auto flags = mark.Opcode ? mark.Capabilities : uint32_t(LUCIORA_CAP_DRAW_PASSTHROUGH);
                    if (managed) _frame.Terrain[(mark.Layer & 3u) - 1] = managed;
                    if (draw && draw->Instances()) {
                        auto* batch = draw->Instances();
                        if (batch->Stride == sizeof(luciora_particle_instance_desc)) {
                            particles.push_back(batch);
                        } else if (mark.Domain == LUCIORA_WORLD_LIT) {
                            rigid.push_back(batch);
                            if (world && (world->DepthViews() || (Pipeline && Pipeline->Mode() == CanvasMode::LinearHdrReactive))) {
                                world->RequireQuads((batch->IndexCount + 5u) / 6u);
                            }
                        }
                    }
                    _frame.DomainCapabilities[mark.Domain] |= flags;
                    nodes.push_back({mark.Domain, flags, raster, managed, draw, ops.size(), mark.Kind(), uint8_t(mark.AlphaMode()), raster->IsClaimed(), false, {}, UINT32_MAX, mark.Opcode ? mark.Atlas : UINT32_MAX, mark.Opcode ? mark.Light : UINT32_MAX, mark.Opcode ? mark.Overlay : UINT32_MAX, mark.Opcode ? mark.AlphaCutoff : 0.0f});
                }
                mark = {};
                break;
            }
            case Opcode::BeginTiledPass:
                tiled = TiledRasterPlan::Decode(_slot, memory, bytes, owner, maxColors, caps.SupportsMemorylessAttachments, kTiledNames[phase], world && phase == 1);
                if (!tiled) {
                    RADRAY_ERR_LOG("Invalid tiled render pass");
                    return false;
                }
                if (phase == 1) {
                    constexpr size_t kBeginTiledHeaderBytes = 32u;
                    const size_t firstTex = worldTiledTextures.size();
                    bool hasDepth = false;
                    if (bytes.size() > kBeginTiledHeaderBytes) {
                        const size_t attCount = (bytes.size() - kBeginTiledHeaderBytes) / sizeof(wire::Attachment);
                        for (size_t i = 0; i < attCount; ++i) {
                            wire::Attachment att{};
                            std::memcpy(&att, bytes.data() + kBeginTiledHeaderBytes + i * sizeof(att), sizeof(att));
                            const auto* tex = ResolveHandle(owner, att.View.Texture);
                            if (tex) {
                                worldTiledTextures.push_back(tex);
                                if (radray::gpu::IsDepthStencilFormat(tex->Desc.Format)) {
                                    hasDepth = true;
                                }
                            }
                        }
                    }
                    worldTiledPasses.push_back(
                        WorldTiledPassSummary{firstTex, worldTiledTextures.size() - firstTex, hasDepth});
                }
                stageIndex = 0;
                raster = tiled->Stages.front();
                break;
            case Opcode::NextTiledStage:
            case Opcode::EndTiledPass:
                if (!tiled || !raster || bytes.size() != sizeof(Header)) return false;
                raster->Finish(memory, rasterOps);
                rasterOps.clear();
                ++stageIndex;
                if (header.Op == Opcode::NextTiledStage) {
                    if (stageIndex >= tiled->Stages.size()) return false;
                    raster = tiled->Stages[stageIndex];
                } else {
                    if (stageIndex != tiled->Stages.size()) return false;
                    ops.emplace_back(tiled);
                    raster = nullptr;
                    tiled = nullptr;
                }
                break;
            case Opcode::BeginCanvas: {
                if (!Pipeline || Pipeline->Mode() != CanvasMode::LinearHdrReactive) return false;
                if (phase != 1 || raster || bytes.size() != sizeof(wire::Pass) + 2 * sizeof(wire::Attachment)) return false;
                luciora_gpu_texture *mirror{}, *depth{};
                std::memcpy(&mirror, bytes.data() + sizeof(wire::Pass), sizeof(luciora_gpu_texture*));
                std::memcpy(&depth, bytes.data() + sizeof(wire::Pass) + sizeof(wire::Attachment), sizeof(luciora_gpu_texture*));
                if (!ResolveHandle(owner, mirror) || !ResolveHandle(owner, depth) || mirror == depth ||
                    !(mirror->Flags & LUCIORA_GPU_TEXTURE_ATTACHMENT) || mirror->Desc.MipLevels != 1 ||
                    mirror->Desc.ArrayLayers != 1 || mirror->Desc.Format != radray::gpu::TextureFormat::RGBA8_UNORM) return false;
                static constexpr std::array<radray::gpu::TextureFormat, 2> kLinearFormats{
                    radray::gpu::TextureFormat::RGBA16_FLOAT,
                    radray::gpu::TextureFormat::R8_UNORM};
                hasViewport = false;
                raster = RasterPassPlan::DecodeClaimed(memory, bytes, owner, maxColors, "World.CanvasClaimed", kLinearFormats);
                if (!raster) return false;
                if (raster->HasDepth()) {
                    worldDepthTargets = &raster->Targets();
                    worldDepthArea = raster->Area();
                    worldDepthLocked = true;
                }
                if (!canvas.Claimable) {
                    flushClears(raster);
                    canvas = {mirror, depth, ops.size(), mirror->Desc.Width, mirror->Desc.Height, true,
                              raster->HasColorClear(), raster->HasDepthClear(),
                              raster->ColorClearValue(), raster->DepthClearValue()};
                } else {
                    if (canvas.Mirror != mirror || canvas.Depth != depth) return false;
                    flushClears();
                }
                break;
            }
            case Opcode::BeginPass:
                hasViewport = false;
                raster = RasterPassPlan::Decode(memory, bytes, owner, maxColors, kPhaseNames[phase]);
                if (!raster) return false;
                if (phase == 1 && !worldDepthLocked && raster->HasDepth()) {
                    const auto* mainDepth = world ? world->Context().MainDepth : nullptr;
                    if (mainDepth) {
                        if (raster->DepthTexture() == mainDepth) {
                            worldDepthTargets = &raster->Targets();
                            worldDepthArea = raster->Area();
                            const bool fullMain = worldDepthArea.X == 0 && worldDepthArea.Y == 0 &&
                                                  worldDepthArea.Width == mainDepth->Desc.Width &&
                                                  worldDepthArea.Height == mainDepth->Desc.Height;
                            if (fullMain) worldDepthLocked = true;
                        }
                    } else if (!worldDepthTargets) {
                        worldDepthTargets = &raster->Targets();
                        worldDepthArea = raster->Area();
                    }
                }
                flushClears(raster);
                break;
            case Opcode::EndPass:
                if (!raster || bytes.size() != sizeof(Header)) return false;
                raster->Finish(memory, rasterOps);
                rasterOps.clear();
                ops.emplace_back(raster);
                raster = nullptr;
                break;
            default: return false;
        }
    }
    flushClears();
    _commands = FreezeFrameArray(memory, ops);
    if (!recordedWorld) _frame.Begin = _frame.End = ops.size();
    if (phase == 1) _frame.End = ops.size();
    if (!worldTiledPasses.empty()) {
        // Classify world-phase tiled passes by explicit target identity rather than stage/attachment counts:
        // - When known world main-target handles exist (claimed canvas Mirror/Depth or WorldScene MainDepth),
        //   only tiled passes binding a main world target (or the blitted presentation target) count as
        //   incompatible world tiled passes; private offscreen tiled passes remain allowed.
        // - When no explicit world main-target handles exist (e.g., omitted WorldScene with non-claimable canvas),
        //   conservatively reject any world-phase tiled pass that binds a depth attachment or the blitted target.
        const luciora_gpu_texture* mainDepth = world ? world->Context().MainDepth : nullptr;
        const luciora_gpu_texture* presented = nullptr;
        for (const auto& cmd : _commands) {
            if (const auto* blit = cmd.Get<Blit>(); blit && !blit->Source.Area.MipLevel) {
                presented = blit->Source.Texture;
                break;
            }
        }
        const bool hasKnownWorldTargets = canvas.Claimable || mainDepth != nullptr;
        for (const auto& summary : worldTiledPasses) {
            bool touchesWorldTarget = false;
            for (size_t i = summary.FirstTexture; i < summary.FirstTexture + summary.TextureCount; ++i) {
                const auto* tex = worldTiledTextures[i];
                if ((canvas.Claimable && (tex == canvas.Mirror || tex == canvas.Depth)) ||
                    (mainDepth != nullptr && tex == mainDepth) ||
                    (presented != nullptr && tex == presented)) {
                    touchesWorldTarget = true;
                    break;
                }
            }
            if (touchesWorldTarget || (!hasKnownWorldTargets && summary.HasDepth)) {
                _frame.HasWorldTiledPass = true;
                break;
            }
        }
    }
    _frame.Nodes = FreezeFrameArray(memory, nodes);
    _frame.Rigid = FreezeFrameArray(memory, rigid);
    _frame.Particles = FreezeFrameArray(memory, particles);
    if (world && !world->Complete()) {
        RADRAY_ERR_LOG("Missing translucent anchor for visible ordered terrain");
        return false;
    }
    if (world && world->HasResident360() && world->DepthViews()) {
        if (!worldDepthTargets && world->Context().MainDepth) {
            auto* fallbackTargets = FrameArray<RasterPassTargets>(memory, 1).data();
            const auto& desc = world->Context().MainDepth->Desc;
            *fallbackTargets = {{}, desc.Width, desc.Height, nullptr};
            worldDepthTargets = fallbackTargets;
            worldDepthArea = {0, 0, desc.Width, desc.Height};
        }
        if (worldDepthTargets) {
            for (uint32_t layer : {uint32_t(LUCIORA_SOLID), uint32_t(LUCIORA_CUTOUT)}) {
                if (!_frame.Terrain[layer]) {
                    if (!world->ExtraDepthOnly(memory, layer, *worldDepthTargets, worldDepthArea, _frame.Terrain[layer])) {
                        return false;
                    }
                    if (_frame.Terrain[layer]) {
                        _frame.SynthesizedTerrainMask |= 1u << layer;
                    }
                }
            }
        }
    }
    if (world) _frame.Layers = world->Layers();
    return !raster && !mark.Opcode && !(phase == 1 && canvas.Claimable) && queries == batch.query_count &&
           frame.Prepare(device) && timestamps.Prepare(device, _slot.GetQueue(), caps.TimestampQueries, timestampTargets);
}

void FrameTapePlan::ReplayTextureBuffer(
    radray::RDGBuilder& graph,
    FrameTextureImports& imports,
    const FrameReadbacks& readbacks,
    const TextureBuffer& op) {
    if (op.ToImage && op.Image.Texture) {
        imports.NotifyTextureMutated(op.Image.Texture->Texture.Get());
    }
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
        CopyBytes(graph, real, op.Offset, buffer, 0, row, region.Height, op.Pitch, pitch);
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
        "Luciora texture-buffer copy",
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
        pass.ReadBuffer(buffer).WriteTexture(texture, {region.ArrayLayer, 1, region.MipLevel, 1});
        if (op.Image.Texture->Texture) graph.MarkOutput(texture);
    } else {
        pass.ReadTexture(texture, {region.ArrayLayer, 1, region.MipLevel, 1}).WriteBuffer(buffer);
        if (intermediate) {
            CopyBytes(graph, buffer, 0, real, op.Offset, row, region.Height, pitch, op.Pitch);
        }
        graph.MarkOutput(real);
    }
}

bool FrameTapePlan::Replay(
    radray::RDGBuilder& graph,
    FrameTextureImports& imports,
    LuisaShaderRuntime& luisa,
    const FrameTimestamps& timestamps,
    const FrameReadbacks& readbacks,
    radray::RDGTextureHandle backBuffer,
    radray::IntrusivePtr<radray::GpuBuffer>& terrainIndices) {
    if (_frame.Scene && !_frame.Scene->ImportIndices(graph, imports.Slot().GetDevice(), terrainIndices, _terrainIndexUpload)) return false;
    for (const auto command : _commands) {
        if (auto* upload = command.Get<Upload>()) {
            imports.RegisterTextureWrite(upload->Target.Texture->Texture.Get());
        } else if (auto* copy = command.Get<Copy>()) {
            imports.RegisterTextureWrite(copy->Destination.Texture->Texture.Get());
        } else if (auto* transfer = command.Get<TextureBuffer>(); transfer && transfer->ToImage) {
            imports.RegisterTextureWrite(transfer->Image.Texture->Texture.Get());
        }
    }

    radray::RDGBufferHandle instanceBuffer;
    if (!_instanceUploads.empty()) {
        instanceBuffer = graph.CreateDynamicBuffer(
            {.MaxSize = _instanceUploads.size(),
             .Usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::Resource,
             .Residency = StreamResidency(_instanceUploads.size())},
            radray::RDGUploadSource::BorrowedBytes(_instanceUploads));
    }
    const luciora_gpu_texture* presented{};
    if (backBuffer.IsValid() && OutputFormat != radray::gpu::SwapChainFormat::BT709_G22_8BIT) {
        for (auto command : _commands)
            if (auto* blit = command.Get<Blit>(); blit && !blit->Source.Area.MipLevel) presented = blit->Source.Texture;
    }
    struct Layers {
        const luciora_gpu_texture* Mirror{};
        radray::RDGTextureHandle Display{}, Ui{};
    } output;
    auto invalidate = [&](const luciora_gpu_texture* target) { if (target == output.Mirror) output = {}; };
    auto emitRange = [&](size_t first, size_t end, bool skipClaimed) {
        for (auto command : _commands.subspan(first, end - first)) {
            if (skipClaimed) {
                if (auto* raster = command.Get<RasterPassPlan>(); raster && raster->IsClaimed()) continue;
            }
            if (auto* ui = command.Get<CompositeUi>()) {
                imports.NotifyTextureMutated(ui->Mirror->Texture.Get());
                const auto mirror = imports.Import(ui->Mirror);
                const auto layer = imports.Import(ui->Ui);
                if (output.Mirror != ui->Mirror || output.Ui.IsValid()) output = {ui->Mirror};
                if (!OutputPassResources::CompositeUi(graph, luisa, mirror, layer, output.Display, ui->Mirror == presented)) return false;
                output.Ui = layer;
                graph.MarkOutput(mirror);
            } else if (auto* clear = command.Get<Clear>()) {
                const auto& target = clear->Target;
                invalidate(target.Texture);
                imports.NotifyTextureMutated(target.Texture->Texture.Get());
                auto handle = imports.Import(
                    target.Texture,
                    target.Full && !(radray::gpu::GetTextureFormatAspects(target.Texture->Desc.Format) & radray::gpu::TextureAspect::Stencil));
                const auto& r = target.Area;
                const bool depth = radray::gpu::IsDepthStencilFormat(target.Texture->Desc.Format);
                const radray::RDGAttachmentSlice slice{r.MipLevel, r.ArrayLayer, 1};
                std::optional<radray::Rect> rect;
                if (!target.Full) rect = radray::Rect{int32_t(r.X), int32_t(r.Y), r.Width, r.Height};
                if (clear->Stencil)
                    graph.AddClearDepthStencil(handle, {0, static_cast<uint8_t>(clear->Value.Value[0])}, slice, false, true, rect);
                else if (depth)
                    graph.AddClearDepthStencil(handle, {clear->Value.Value[0], 0}, slice, true, false, rect);
                else
                    graph.AddClearColor(handle, clear->Value, slice, rect);
                if (target.Texture->Texture) graph.MarkOutput(handle);
            } else if (auto* upload = command.Get<Upload>()) {
                invalidate(upload->Target.Texture);
                imports.NotifyTextureMutated(upload->Target.Texture->Texture.Get());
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
            } else if (auto* transfer = command.Get<TextureBuffer>()) {
                if (transfer->ToImage) invalidate(transfer->Image.Texture);
                ReplayTextureBuffer(graph, imports, readbacks, *transfer);
            } else if (auto* tiled = command.Get<TiledRasterPlan>()) {
                if (output.Mirror && tiled->WritesColor(output.Mirror)) output = {};
                tiled->Replay(graph, imports, timestamps, instanceBuffer);
            } else if (auto* raster = command.Get<RasterPassPlan>()) {
                if (output.Mirror && raster->WritesColor(output.Mirror)) output = {};
                raster->Replay(graph, imports, timestamps, instanceBuffer);
            } else if (auto timestamp = command.Get<Timestamp>()) {
                timestamps.Write(graph, timestamp->PhysicalIndex);
            } else if (auto* blit = command.Get<Blit>()) {
                if (backBuffer.IsValid()) {
                    const auto& r = blit->Source.Area;
                    const auto source = imports.Import(blit->Source.Texture);
                    const bool useLayers = output.Mirror == presented && blit->Source.Texture == presented && !r.MipLevel;
                    OutputPassResources::AddPass(graph, luisa, source, backBuffer, r.Width, r.Height, r.MipLevel, true, OutputFormat, Presentation,
                                                 useLayers ? output.Display : radray::RDGTextureHandle{}, useLayers ? output.Ui : radray::RDGTextureHandle{});
                }
            } else {
                const auto& imageCopy = *command.Get<Copy>();
                invalidate(imageCopy.Destination.Texture);
                imports.NotifyTextureMutated(imageCopy.Destination.Texture->Texture.Get());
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
        return true;
    };
    auto emit = [&](size_t first, size_t end) { return emitRange(first, end, false); };
    auto emitSideEffects = [&](size_t first, size_t end) { return emitRange(first, end, true); };
    auto passCommandIndex = [&](const RasterPassPlan* pass, size_t hint) -> size_t {
        if (!pass) return hint;
        for (size_t i = hint; i < _commands.size(); ++i) {
            if (_commands[i].Get<RasterPassPlan>() == pass) return i;
        }
        return hint;
    };
    auto hasSideEffects = [&](size_t first, size_t end) -> bool {
        if (first >= end) return false;
        first = std::min(first, _commands.size());
        end = std::min(end, _commands.size());
        for (size_t i = first; i < end; ++i) {
            if (auto* raster = _commands[i].Get<RasterPassPlan>(); raster && raster->IsClaimed()) continue;
            return true;
        }
        return false;
    };
    auto hasInterveningWrite = [&](const ImmediateDraw& draw, size_t first, size_t end) -> bool {
        if (first >= end) return false;
        first = std::min(first, _commands.size());
        end = std::min(end, _commands.size());
        for (size_t i = first; i < end; ++i) {
            const auto command = _commands[i];
            if (auto* raster = command.Get<RasterPassPlan>()) {
                if (!raster->IsClaimed() && raster->WritesAnyTextureOf(draw)) return true;
            } else if (auto* tiled = command.Get<TiledRasterPlan>()) {
                if (tiled->WritesAnyTextureOf(draw)) return true;
            } else if (auto* write = command.Get<WriteBuffer>()) {
                if (draw.ReadsBufferRange(write->Target, write->Offset, write->Borrowed.size())) return true;
            } else if (auto* copyBuf = command.Get<CopyBuffer>()) {
                if (draw.ReadsBufferRange(copyBuf->Destination, copyBuf->DstOffset, copyBuf->Size)) return true;
            } else if (auto* upload = command.Get<Upload>()) {
                if (draw.ReadsTexture(upload->Target.Texture)) return true;
            } else if (auto* clear = command.Get<Clear>()) {
                if (draw.ReadsTexture(clear->Target.Texture)) return true;
            } else if (auto* copyImg = command.Get<Copy>()) {
                if (draw.ReadsTexture(copyImg->Destination.Texture)) return true;
            } else if (auto* ui = command.Get<CompositeUi>()) {
                if (draw.ReadsTexture(ui->Mirror)) return true;
            } else if (auto* transfer = command.Get<TextureBuffer>()) {
                if (transfer->ToImage) {
                    if (draw.ReadsTexture(transfer->Image.Texture)) return true;
                } else {
                    const uint64_t row = uint64_t(transfer->Image.Area.Width) *
                                         radray::gpu::GetTextureFormatBytesPerPixel(transfer->Image.Texture->Desc.Format);
                    const uint64_t bytes = (transfer->Image.Area.Height - 1u) * transfer->Pitch + row;
                    if (draw.ReadsBufferRange(transfer->Buffer, transfer->Offset, bytes)) return true;
                }
            }
        }
        return false;
    };
    if (!emit(0, _frame.Begin)) return false;
    if (_frame.Begin != _frame.End || _frame.Scene != nullptr || _frame.HasWorldTiledPass) {
        WorldGraph worldGraph{graph, imports, luisa, instanceBuffer, emit, emitSideEffects, {}, &timestamps, passCommandIndex, hasSideEffects, hasInterveningWrite};
        if (!Pipeline || !Pipeline->SetupGraph(worldGraph, _frame)) return false;
        if (worldGraph.Display.IsValid()) output = {_frame.Canvas.Mirror, worldGraph.Display, {}};
    }
    return emit(_frame.End, _commands.size());
}
}  // namespace luciora
