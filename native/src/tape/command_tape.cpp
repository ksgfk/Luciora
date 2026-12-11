#include <luciora/tape/command_tape.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <numeric>
#include <optional>
#include <utility>

#include <radray/logger.h>
#include <radray/profiler.h>
#include <luciora/tape/output_pass.h>
#include <luciora/pipeline/urp_renderer.h>
#include <luciora/pipeline/raster_records.h>
#include <luciora/pipeline/scriptable_renderer.h>

namespace luciora {
bool TapeCompiler::HasOffscreenCommands() const noexcept { return _hasOffscreenCommands; }

bool TapeCompiler::HasBlit() const noexcept { return _hasBlit; }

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
    BlitMaterial = 17,
    BlitRegisteredMaterial,
    ExecuteWorld,
    SetViewport
};

struct Header {
    Opcode Op;
    uint32_t Size;
};

struct WireRegion {
    lc_texture* Id;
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
    lc_buffer* Id;
    uint64_t Offset;
    uint64_t Size;
    uint64_t UploadOffset;
};

struct WireBlit {
    Header Head;
    lc_texture* Texture;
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

TapeCompiler::CountingUpstream::CountingUpstream(std::pmr::memory_resource& upstream) noexcept
    : _upstream(upstream) {}

void* TapeCompiler::CountingUpstream::do_allocate(size_t bytes, size_t alignment) {
    void* data = _upstream.allocate(bytes, alignment);
    ++Calls;
    Bytes += bytes;
    return data;
}

void TapeCompiler::CountingUpstream::do_deallocate(void* data, size_t bytes, size_t alignment) {
    _upstream.deallocate(data, bytes, alignment);
}

bool TapeCompiler::CountingUpstream::do_is_equal(const std::pmr::memory_resource& other) const noexcept {
    return this == &other;
}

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
    _viewStorage.clear();
    _uploads.clear();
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

void TapeCompiler::FinishUploads(std::pmr::vector<GeometryUpload>& uploads) {
    _uploads.assign(std::make_move_iterator(uploads.begin()), std::make_move_iterator(uploads.end()));
    _worldUploads = _uploads;
}

void FrameTapePlan::Measure(lc_frame_metrics& metrics) const {
    for (const auto& view : _views) {
        for (const auto& geometry : view.Uploads) metrics.terrain_upload_bytes += geometry.Source.GetMaxSize();
    }
    for (const auto& geometry : _worldUploads) metrics.scene_upload_bytes += geometry.Source.GetMaxSize();
    metrics.scene_upload_bytes += _instanceUploads.size();
    metrics.scene_upload_bytes += uint64_t(_geometryIndirectArgs.size()) * sizeof(radray::gpu::DrawIndexedIndirectArguments);
    MeasureCommands(_commands, metrics);
}

void FrameTapePlan::MeasureCommands(std::span<const TapeOp> commands, lc_frame_metrics& metrics) {
    for (const auto& command : commands) {
        if (const auto* raster = command.Get<RasterPassPlan>())
            raster->Measure(metrics);
        else if (const auto* worldPlan = command.Get<WorldRenderPlan>())
            worldPlan->Measure(metrics);
        else if (const auto* upload = command.Get<Upload>())
            metrics.texture_upload_bytes += upload->Pixels.size();
        else if (const auto* write = command.Get<WriteBuffer>())
            metrics.scene_upload_bytes += write->Borrowed.size();
    }
}

bool TapeCompiler::PrepareViews(
    const lc_batch_desc& batch,
    TerrainResidency& terrain,
    const MeshPassResources& mesh,
    bool indirect) {
    auto& slot = _slot;
    if (batch.struct_size != sizeof(batch) || batch.view_reserved || (batch.view_count && !batch.views) || batch.view_count > 65536) {
        return false;
    }
    _viewStorage.resize(batch.view_count);
    _views = _viewStorage;
    const auto& caps = slot.GetDevice().GetCapabilities();
    std::pmr::vector<GeometryUpload> uploads(&slot.GetScratchMemoryResource());
    for (size_t i = 0; i < _views.size(); ++i) {
        auto& view = _views[i];
        auto& cache = terrain.View(i);
        view.Draws = &cache.Draws;
        view.Mesh = &mesh;
        view.Capabilities = &caps;
        view.UseIndirect = indirect;
        view.IndirectLimit = caps.Limits.MaxDrawIndirectCount;
        if (!terrain.PrepareFrame(batch.views[i], mesh, {slot, uploads, cache, indirect}, view.Frame)) return false;
        view.Uploads.assign(std::make_move_iterator(uploads.begin()), std::make_move_iterator(uploads.end()));
        uploads.clear();
    }
    return true;
}

bool TapeCompiler::Compile(
    const lc_batch_desc& batch,
    lc_renderer* owner,
    const SrpShaderLibrary& shaders,
    const ScriptableRenderer& worldRenderer,
    const StaticGeometryRegistry& staticGeometry,
    const TerrainResidency& terrain,
    FrameReadbacks& frame,
    FrameTimestamps& timestamps) {
    RADRAY_PROFILE_SCOPE_N("Luciora.TapeCompiler.Compile");
    auto& device = _slot.GetDevice();
    const auto& caps = device.GetCapabilities();
    if (!_records) {
        _recordsBuffer = _recordsHeap.allocate(_recordsCapacity, alignof(std::max_align_t));
        _records.emplace(_recordsBuffer, _recordsCapacity, &_recordsUpstream);
    }
    auto& memory = *_records;
    std::pmr::vector<TimestampTarget> timestampTargets(&_slot.GetScratchMemoryResource());
    std::pmr::vector<radray::gpu::DrawIndexedIndirectArguments> arguments(&_slot.GetScratchMemoryResource());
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
    const uint32_t maxColors = caps.Limits.MaxColorAttachments;
    const bool canGeometryIndirect = caps.Features.IndirectDraw && caps.Features.IndirectFirstInstance && caps.Limits.MaxDrawIndirectCount >= 2;
    const uint32_t indirectLimit = caps.Limits.MaxDrawIndirectCount;
    if (batch.struct_size != sizeof(batch) || (batch.flags & ~LC_BATCH_MEASURE) || batch.reserved || batch.query_reserved ||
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
    uint32_t worldIndex = 0;
    const WorldDrawContext worldContext{owner, memory, _slot.GetScratchMemoryResource(), _views, staticGeometry, terrain,
                                        _instanceUploads, arguments, canGeometryIndirect, indirectLimit, maxColors};
    RasterPassPlan* raster = nullptr;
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
        if (raster && header.Op != Opcode::Draw &&
            header.Op != Opcode::WriteTimestamp && header.Op != Opcode::SetViewport && header.Op != Opcode::EndPass) {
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
            case Opcode::SetViewport: {
                struct WireViewport { Header Head; radray::Rect Area; } wire{};
                if (!raster || !Read(bytes, wire) || wire.Area.X < 0 || wire.Area.Y < 0 || !wire.Area.Width || !wire.Area.Height) return false;
                auto* area = FrameArray<radray::Rect>(memory, 1).data();
                *area = wire.Area;
                rasterOps.emplace_back(area);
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
                if (!Read(bytes, wire) || _hasBlit) return false;
                auto* entry = ResolveHandle(owner, wire.Texture);
                if (!entry || wire.Mip >= entry->Desc.MipLevels || entry->Desc.ArrayLayers != 1 ||
                    !(entry->Flags & LC_TEXTURE_READBACK) ||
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
                    lc_query_pool* Pool;
                    uint32_t Slot;
                    uint32_t Reserved;
                } wire{};
                if (!Read(bytes, wire) || wire.Reserved || queries >= batch.query_count || timestampTargets.size() == UINT32_MAX) return false;
                const auto& declared = batch.queries[queries++];
                if (declared.reserved || declared.pool != wire.Pool || declared.slot != wire.Slot) return false;
                auto* pool = ResolveHandle(owner, wire.Pool);
                if (!pool || wire.Slot >= pool->Storage->Slots.size()) return false;
                if (raster)
                    raster->WriteTimestamp(rasterOps, uint32_t(timestampTargets.size()));
                else
                    append(Timestamp{uint32_t(timestampTargets.size())});
                timestampTargets.push_back({pool->Storage, wire.Slot});
                break;
            }
            case Opcode::WriteBufferBytes: {
                WireWriteBuffer wire{};
                if (!Read(bytes, wire)) return false;
                auto target = ResolveHandle(owner, wire.Id);
                if (!target || !(target->Usage & LC_BUFFER_COPY_DST) || !BufferContainsRange(*target, wire.Offset, wire.Size) ||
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
                    lc_buffer* Source;
                    lc_buffer* Destination;
                    uint64_t SrcOffset;
                    uint64_t DstOffset;
                    uint64_t Size;
                } wire{};
                if (!Read(bytes, wire)) return false;
                auto src = ResolveHandle(owner, wire.Source);
                auto dst = ResolveHandle(owner, wire.Destination);
                if (!src || !dst || !(src->Usage & LC_BUFFER_COPY_SRC) || !(dst->Usage & LC_BUFFER_COPY_DST) ||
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
                    lc_buffer* Buffer;
                    uint64_t Offset;
                    uint64_t Pitch;
                } wire{};
                if (!Read(bytes, wire) || !resolve(wire.Image, region)) return false;
                const bool toImage = header.Op == Opcode::BufferToTexture;
                auto buffer = ResolveHandle(owner, wire.Buffer);
                const auto& image = region.Texture->Desc;
                const uint64_t row = uint64_t(region.Area.Width) * radray::gpu::GetTextureFormatBytesPerPixel(image.Format);
                if (!buffer || !(buffer->Usage & (toImage ? LC_BUFFER_COPY_SRC : LC_BUFFER_COPY_DST)) ||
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
            case Opcode::ExecuteWorld: {
                struct Wire {
                    Header Cmd;
                    uint32_t Index, Reserved;
                } anchor{};
                if (!Read(bytes, anchor) || anchor.Reserved ||
                    anchor.Index != worldIndex || worldIndex >= batch.world_count) return false;
                const auto& descriptor = batch.worlds[worldIndex++];
                auto* worldPlan = worldRenderer.Prepare(descriptor, worldContext);
                if (!worldPlan) {
                    RADRAY_ERR_LOG("Invalid world frame {}", anchor.Index);
                    return false;
                }
                ops.emplace_back(worldPlan);
                break;
            }
            case Opcode::Draw:
                if (!raster || !raster->AddDraw(memory, rasterOps, bytes, owner)) return false;
                break;
            case Opcode::BeginPass:
                raster = RasterPassPlan::Decode(memory, bytes, owner, maxColors);
                if (!raster) return false;
                flushClears(raster);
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
    _geometryIndirectArgs = FreezeFrameArray(memory, arguments);
    bool sampleWorld = false;
#ifdef RADRAY_ENABLE_PROFILER
    sampleWorld = batch.world_count && (batch.flags & LC_BATCH_MEASURE) && (_slot.GetFrameId() % 64 == 0);
#endif
    return !raster && worldIndex == batch.world_count &&
           queries == batch.query_count &&
           frame.Prepare(device) && timestamps.Prepare(device, _slot.GetQueue(), timestampTargets, sampleWorld);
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
        pass.ReadBuffer(buffer).WriteTexture(texture);
        if (op.Image.Texture->Texture) graph.MarkOutput(texture);
    } else {
        pass.ReadTexture(texture).WriteBuffer(buffer);
        if (intermediate) {
            CopyBytes(graph, buffer, 0, real, op.Offset, row, region.Height, pitch, op.Pitch);
        }
        graph.MarkOutput(real);
    }
}

void FrameTapePlan::Replay(
    radray::RDGBuilder& graph,
    FrameTextureImports& imports,
    SrpShaderLibrary& shaders,
    const FrameTimestamps& timestamps,
    const FrameReadbacks& readbacks,
    radray::RDGTextureHandle backBuffer) {
    for (const auto command : _commands) {
        if (auto* upload = command.Get<Upload>()) {
            imports.RegisterTextureWrite(upload->Target.Texture->Texture.Get());
        } else if (auto* copy = command.Get<Copy>()) {
            imports.RegisterTextureWrite(copy->Destination.Texture->Texture.Get());
        } else if (auto* transfer = command.Get<TextureBuffer>(); transfer && transfer->ToImage) {
            imports.RegisterTextureWrite(transfer->Image.Texture->Texture.Get());
        }
    }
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
    for (auto& view : _views) view.Import(graph);
    const lc_texture* presented{};
    if (backBuffer.IsValid() && OutputFormat != radray::gpu::SwapChainFormat::BT709_G22_8BIT) {
        for (auto command : _commands)
            if (auto* blit = command.Get<Blit>(); blit && !blit->Source.Area.MipLevel) presented = blit->Source.Texture;
    }
    UrpSceneColor* layers{};
    UrpSceneColor* pending{};
    const lc_world_state* pendingView{};
    auto resolve = [&] {
        if (pending) pending->EndGraph(graph);
        pending = nullptr;
    };
    std::pmr::unordered_set<const lc_texture*> derived{imports.Scratch()};
    for (auto command : _commands) {
        if (auto* worldPlan = command.Get<WorldRenderPlan>()) {
            auto* scene = worldPlan->SceneColor;
            if (pending && scene && scene->Load && scene->Output.texture == pending->Output.texture &&
                scene->Output.mip == pending->Output.mip && scene->Output.layer == pending->Output.layer &&
                pending->Area.Width == pending->Color.Descriptor.Width && pending->Area.Height == pending->Color.Descriptor.Height &&
                scene->Area.Width == scene->Color.Descriptor.Width && scene->Area.Height == scene->Color.Descriptor.Height) {
                scene->Color.Handle = pending->Color.Handle;
                pending = nullptr;
            }
            resolve();
            if (scene && scene->Output.texture == presented) {
                scene->Headroom = Presentation.Headroom;
                scene->DualLayer = !scene->Output.mip && !scene->Output.layer && scene->Area.Width == scene->Color.Descriptor.Width && scene->Area.Height == scene->Color.Descriptor.Height;
                layers = scene->DualLayer ? scene : nullptr;
                derived.clear();
                if (layers) derived.insert(presented);
            }
            worldPlan->BuildGraph(graph, imports, timestamps, instanceBuffer, geometryIndirectBuffer, true);
            pending = scene;
            pendingView = worldPlan->View;
        } else if (auto* clear = command.Get<Clear>()) {
            const auto& target = clear->Target;
            if (pending && target.Texture == pending->Output.texture) resolve();
            if (target.Texture == presented)
                layers = nullptr;
            else if (layers && target.Full)
                derived.erase(target.Texture);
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
            if (pending && upload->Target.Texture == pending->Output.texture) resolve();
            if (upload->Target.Texture == presented)
                layers = nullptr;
            else if (layers && upload->Target.Full)
                derived.erase(upload->Target.Texture);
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
            if (pending && transfer->Image.Texture == pending->Output.texture) resolve();
            if (transfer->ToImage && transfer->Image.Texture == presented)
                layers = nullptr;
            else if (layers && transfer->ToImage && transfer->Image.Full)
                derived.erase(transfer->Image.Texture);
            ReplayTextureBuffer(graph, imports, readbacks, *transfer);
        } else if (auto* raster = command.Get<RasterPassPlan>()) {
            if (pending) {
                const auto* target = raster->Color(0).Texture;
                if (target == pending->Output.texture && !pending->Output.mip && !pending->Output.layer &&
                    pending->Area.Width == pending->Color.Descriptor.Width && pending->Area.Height == pending->Color.Descriptor.Height && raster->RetargetViewModel(pending->Color)) {
                    imports.SetWorldView(pendingView);
                    raster->Replay(graph, imports, timestamps, instanceBuffer, geometryIndirectBuffer);
                    imports.SetWorldView(nullptr);
                    continue;
                }
                if (raster->WritesColor(pending->Output.texture) || raster->Samples(pending->Output.texture)) resolve();
            }
            if (layers) {
                const bool rewritten = std::ranges::any_of(derived, [raster](const auto* texture) { return raster->Samples(texture); });
                if (raster->WritesColor(presented)) {
                    if (!rewritten && raster->CanReplayOverlay()) {
                        raster->ReplayOverlay(graph, imports, timestamps, shaders, layers->HdrWorld, layers->Ui);
                        continue;
                    }
                    layers = nullptr;
                } else {
                    for (uint32_t slot = 0; slot < raster->ColorCount(); ++slot) {
                        const auto color = raster->Color(slot);
                        if (rewritten && color.Texture)
                            derived.insert(color.Texture);
                        else if (color.ClearsTexture)
                            derived.erase(color.Texture);
                    }
                }
            }
            raster->Replay(graph, imports, timestamps, instanceBuffer, geometryIndirectBuffer);
        } else if (auto timestamp = command.Get<Timestamp>()) {
            timestamps.Write(graph, timestamp->PhysicalIndex);
        } else if (auto* material = command.Get<DataDrivenBlitPass>()) {
            if (pending && (material->Destination() == pending->Output.texture || material->Samples(pending->Output.texture))) resolve();
            if (layers) {
                if (material->Destination() == presented)
                    layers = nullptr;
                else if (std::ranges::any_of(derived, [material](const auto* texture) { return material->Samples(texture); }))
                    derived.insert(material->Destination());
                else
                    derived.erase(material->Destination());
            }
            material->AddPass(graph, imports, shaders);
        } else if (auto* blit = command.Get<Blit>()) {
            resolve();
            if (backBuffer.IsValid()) {
                const auto& r = blit->Source.Area;
                const auto source = imports.Import(blit->Source.Texture);
                const bool useLayers = layers && blit->Source.Texture == presented && !r.MipLevel;
                OutputPassResources::AddPass(graph, shaders, source, backBuffer, r.Width, r.Height, r.MipLevel, true, OutputFormat, Presentation,
                                             useLayers ? layers->HdrWorld.Handle : radray::RDGTextureHandle{}, useLayers ? layers->Ui.Handle : radray::RDGTextureHandle{});
            }
        } else {
            const auto& imageCopy = *command.Get<Copy>();
            if (pending && (imageCopy.Source.Texture == pending->Output.texture || imageCopy.Destination.Texture == pending->Output.texture)) resolve();
            if (layers) {
                if (imageCopy.Destination.Texture == presented)
                    layers = nullptr;
                else if (derived.contains(imageCopy.Source.Texture))
                    derived.insert(imageCopy.Destination.Texture);
                else if (imageCopy.Destination.Full)
                    derived.erase(imageCopy.Destination.Texture);
            }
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
    resolve();
}
}  // namespace luciora
