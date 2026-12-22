#include <luciora/world/world_renderer.h>
#include <luciora/abi/exception.h>
#include <luciora/geometry/terrain_draw.h>
#include <luciora/pipeline/raster_records.h>
#include <radray/logger.h>
#include <radray/profiler.h>
#include <algorithm>
#include <bit>
#include <chrono>
#include <cstring>

namespace luciora {
namespace {
using Clock = std::chrono::steady_clock;
uint64_t Elapsed(Clock::time_point start) {
    return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count());
}
template <class T>
std::span<T> Scratch(std::pmr::memory_resource& memory, size_t count) {
    static_assert(std::is_trivial_v<T>);
    if (!count) return {};
    auto* data = std::pmr::polymorphic_allocator<T>(&memory).allocate(count);
    std::uninitialized_default_construct_n(data, count);
    return {data, count};
}
}  // namespace
bool WorldRenderer::Capture(std::pmr::memory_resource& memory, std::span<const radray::byte> bytes, VisibleScene& scene, luciora_gpu_renderer* owner, SrpShaderLibrary& shaders) {
    RADRAY_PROFILE_SCOPE_N("Luciora.WorldRenderer.Capture");
    struct Header {
        uint32_t Opcode, Size;
        uint64_t Epoch;
        uint32_t Resources, Updated, Visible, Removed;
        luciora_world_view_desc View;
        uint32_t Options;
    } header{};
    static_assert(sizeof(Header) == 296 && sizeof(Resource) == 16);
    if (bytes.size() < sizeof(header)) return false;
    std::memcpy(&header, bytes.data(), sizeof(header));
    const uint64_t extent = sizeof(header) + uint64_t(header.Resources) * sizeof(Resource) + header.Updated + header.Visible + header.Removed;
    if (((extent + 7) & ~uint64_t(7)) != bytes.size() || header.Updated % sizeof(luciora_terrain_section_desc) || header.Visible % 4 || header.Removed % 4 ||
        (header.Options & 255) > 4 || (header.Options & ~511u)) return false;
    _views = header.Options & 255;
    _indexed = (header.Options & 256) != 0;
    _shaders = &shaders;
    _view = header.View;
    bytes = bytes.subspan(sizeof(header));
    auto resources = FrameArray<Resource>(memory, header.Resources);
    for (auto& r : resources) {
        std::memcpy(&r, bytes.data(), sizeof(r));
        bytes = bytes.subspan(sizeof(r));
        r.Buffer = ResolveHandle(owner, r.Buffer);
        if (!r.Id || !r.Buffer || !r.Buffer->Gpu || IsReadbackBuffer(*r.Buffer)) return false;
    }
    _resources = resources;
    _resourceSlots = FrameArray<uint32_t>(memory, std::bit_ceil(2 * resources.size() + 1));
    const size_t mask = _resourceSlots.size() - 1;
    for (uint32_t i = 0; i < resources.size(); ++i) {
        size_t slot = resources[i].Id & mask;
        while (_resourceSlots[slot]) {
            if (resources[_resourceSlots[slot] - 1].Id == resources[i].Id) return false;
            slot = (slot + 1) & mask;
        }
        _resourceSlots[slot] = i + 1;
    }
    auto updates = std::span{reinterpret_cast<const luciora_terrain_section_desc*>(bytes.data()), header.Updated / sizeof(luciora_terrain_section_desc)};
    bytes = bytes.subspan(header.Updated);
    auto visible = std::span{reinterpret_cast<const uint32_t*>(bytes.data()), header.Visible / 4};
    auto removed = std::span{reinterpret_cast<const uint32_t*>(bytes.data() + header.Visible), header.Removed / 4};
    if (!scene.Apply(header.Epoch, _view, removed, updates, visible)) {
        RADRAY_ERR_LOG("Invalid world delta ({} sections, {} visible, {} removed)", updates.size(), visible.size(), removed.size());
        return false;
    }
    _layers = scene.Layers();
    return true;
}

uint32_t WorldRenderer::ResourceIndex(uint64_t id) const noexcept {
    const size_t mask = _resourceSlots.size() - 1;
    size_t slot = id & mask;
    while (const auto value = _resourceSlots[slot]) {
        if (_resources[value - 1].Id == id) return value;
        slot = (slot + 1) & mask;
    }
    return 0;
}

bool WorldRenderer::Terrain(std::pmr::memory_resource& memory, const WorldDraw& mark, std::span<const radray::byte> bytes, luciora_gpu_renderer* owner, const RasterPassTargets& targets, radray::Rect area, ManagedTerrain*& result) {
    const auto layer = mark.Layer - 1;
    if (layer > 1 || targets.Formats.size() != 1) return false;
    if (_drawn & (1u << layer)) return true;
    wire::Draw draw{};
    if (!wire::ReadRasterHeader(bytes, draw)) return false;
    auto& pass = FrameArray<ManagedTerrain>(memory, 1).front();
    pass._area = area;
    pass._targets = &targets;
    for (uint32_t i = 0; i < draw.Bindings; ++i) {
        luciora_gpu_world_binding b{};
        std::memcpy(&b, bytes.data() + sizeof(draw) + i * sizeof(b), sizeof(b));
        if (b.kind != 5) continue;
        const uint32_t route = (b.routing << 16) | b.slot;
        auto* image = route == mark.Atlas ? &pass._atlas : route == mark.Light ? &pass._light
                                                                               : nullptr;
        if (!image) continue;
        image->Binding = b;
        image->Texture = ResolveHandle(owner, reinterpret_cast<luciora_gpu_texture*>(b.resource));
    }
    if (!pass._atlas.Texture || !pass._light.Texture) return false;
    _drawn |= 1u << layer;
    if (!pass.Create(memory, *this, layer)) return false;
    if (pass._args.empty()) return true;
    pass._extra = FrameArray<ManagedTerrain>(memory, _views);
    for (auto& depth : pass._extra) {
        depth._area = area;
        depth._targets = &targets;
        depth.Cull(memory, pass);
    }
    result = &pass;
    return true;
}

bool ManagedTerrain::Create(std::pmr::memory_resource& memory, WorldRenderer& world, uint32_t layer) {
    RADRAY_PROFILE_SCOPE_N("Luciora.WorldRenderer.Pack");
    _world = &world;
    const auto start = Clock::now();
    _indexed = world._indexed;
    const auto& view = world._view;
    std::copy_n(view.projection, 16, _params.Projection);
    std::copy_n(view.view_rotation, 16, _params.Rotation);
    std::copy_n(view.camera_block, 3, _params.Camera);
    std::copy_n(view.camera_fraction, 3, _params.Fraction);
    std::copy_n(view.fog_color, 4, _params.Color);
    std::copy_n(view.fog_distances, 4, _params.Fog);
    _cutout = layer == LUCIORA_CUTOUT;
    _params.Cutoff = _cutout ? 0.5f : 0.0f;
    {
        _params.Pixel[0] = 1.0f / float(_atlas.Texture->Desc.Width);
        _params.Pixel[1] = 1.0f / float(_atlas.Texture->Desc.Height);
        for (int i = 0; i < 2; ++i) _params.Shrink[i] = 1.0f / 32768.0f - _params.Pixel[i] / 256.0f;
    }
    struct Entry {
        const VisibleLayer* Item;
        uint32_t Group, PageId;
    };

    auto entries = Scratch<Entry>(memory, world._layers.size());
    size_t n = 0;
    uint32_t maxQuads = 0;
    std::pmr::vector<Batch> batches(&memory);
    const size_t width = world._resources.size() + 1;
    // Index small tables directly, but bound scratch space for unusually fragmented scenes.
    auto pairs = FrameArray<uint32_t>(memory, width <= 256 ? width * width : 0);
    auto geometrySources = FrameArray<uint32_t>(memory, width);
    auto dataSources = FrameArray<uint32_t>(memory, width);
    for (const auto& item : world._layers) {
        const auto& desc = *item.Layer;
        if (desc.layer != layer) continue;

        if (n && _compact != (desc.format == LUCIORA_TERRAIN_SODIUM_COMPACT)) return false;
        _compact = desc.format == LUCIORA_TERRAIN_SODIUM_COMPACT;
        if (!_compact) _indexed = false;
        const auto arenaId = world.ResourceIndex(desc.heap_resource_id);
        auto tagId = desc.tag_slice.resource_id ? world.ResourceIndex(desc.tag_slice.resource_id) : 0;
        auto* arena = arenaId ? world._resources[arenaId - 1].Buffer : nullptr;
        auto* tags = tagId ? world._resources[tagId - 1].Buffer : nullptr;
        if (!arena || !BufferContainsRange(*arena, desc.byte_offset, desc.byte_size) || desc.index_resource_id ||
            (desc.tag_slice.resource_id && (!tags || !BufferContainsRange(*tags, desc.tag_slice.byte_offset, desc.tag_slice.byte_size)))) return false;
        uint32_t page = 0;
        if (_indexed && tags) {
            while (page < _pageCount && _pages[page].Buffer != tags) ++page;
            if (page >= kPages) {
                RADRAY_ERR_LOG("Tag descriptor capacity exceeded");
                return false;
            }
            if (page == _pageCount) _pages[_pageCount++].Buffer = tags;
            tags = nullptr;
            tagId = 0;
        }
        uint32_t group = 0;
        if (pairs.empty()) {
            while (group < batches.size() && (batches[group].Arena != arena || batches[group].Tags != tags)) ++group;
        } else {
            auto& pair = pairs[arenaId * width + tagId];
            if (!pair) pair = uint32_t(batches.size()) + 1;
            group = pair - 1;
        }
        if (group == batches.size()) {
            auto& b = batches.emplace_back();
            b.Arena = arena;
            b.Tags = tags;
            auto& geom = geometrySources[arenaId];
            auto& data = dataSources[_compact ? tagId : arenaId];
            if (!geom) geom = group + 1;
            if (!data) data = group + 1;
            b.GeometrySource = geom - 1;
            b.DataSource = data - 1;
        }
        ++batches[group].Count;
        entries[n++] = {&item, group, page};
        maxQuads = std::max(maxQuads, desc.face_count);
    }
    if (!n) return true;
    _batches = FreezeFrameArray(memory, batches);
    uint32_t offset = 0;
    for (auto& group : _batches) {
        group.First = offset;
        offset += group.Count;
        group.Count = 0;
    }
    auto sorted = Scratch<Entry>(memory, n);
    if (world._views) {
        _ranges = Scratch<Range>(memory, n);
        _bounds = Scratch<FrustumBlock>(memory, (n + FrustumBlock::Width - 1) / FrustumBlock::Width);
        _bounds.back() = {};
    }
    for (const auto& entry : entries.first(n)) {
        auto& group = _batches[entry.Group];
        sorted[group.First + group.Count++] = entry;
    }
    const size_t capacity = n * (layer == LUCIORA_SOLID || _compact ? LUCIORA_BUCKET_COUNT : 1);
    auto args = Scratch<TerrainArgument>(memory, capacity);
    auto headers = Scratch<TerrainHeader>(memory, capacity);
    uint32_t count = 0;
    for (auto& group : _batches) {
        const auto items = sorted.subspan(group.First, group.Count);
        group.Start = group.First;
        group.Items = group.Count;
        group.First = count;
        uint32_t row = group.Start;
        for (const auto& entry : items) {
            auto* item = entry.Item;
            std::array<TerrainArgument, LUCIORA_BUCKET_COUNT> temp;
            const auto length = VisibleScene::Emit(*item, count, temp);
            if (count + length > capacity) return false;
            if (!_ranges.empty()) {
                auto& block = _bounds[row / FrustumBlock::Width];
                const auto lane = row % FrustumBlock::Width;
                auto& range = _ranges[row++];
                range.First = count;
                range.Count = uint32_t(length);
                for (unsigned a = 0; a < 3; ++a) {
                    float origin = float(int64_t(item->Section->origin[a]) - view.camera_block[a]) - view.camera_fraction[a];
                    block.Min[a][lane] = origin + item->Section->min_xyz[a];
                    block.Max[a][lane] = origin + item->Section->max_xyz[a];
                }
            }
            for (size_t j = 0; j < length; ++j) {
                args[count] = temp[j];
                if (!VisibleScene::Subdraw(*item, temp[j].BaseVertex, headers[count])) return false;
                if (_indexed && headers[count].TagByteOffset != UINT32_MAX) headers[count].Constant[0] = entry.PageId;
                ++count;
            }
        }
        group.Count = count - group.First;
    }
    _headers = headers.first(count);
    _args = args.first(count);
    if (count) world._maxQuads = std::max(world._maxQuads, maxQuads);
    _planNs = Elapsed(start);
    return true;
}

void ManagedTerrain::Cull(std::pmr::memory_resource& memory, const ManagedTerrain& source) {
    RADRAY_PROFILE_SCOPE_N("Luciora.WorldRenderer.DepthCull");
    const auto start = Clock::now();
    _world = source._world;
    _params = source._params;
    _compact = source._compact;
    _indexed = source._indexed;
    _depth = true;
    _batches = FrameArray<Batch>(memory, source._batches.size());
    auto outside = Scratch<uint32_t>(memory, source._ranges.size());
    Frustum::From(_world->_view).Cull(source._bounds, outside);
    auto args = Scratch<TerrainArgument>(memory, source._args.size());
    uint32_t count = 0;
    for (size_t i = 0; i < _batches.size(); ++i) {
        auto& dst = _batches[i];
        dst = source._batches[i];
        dst.First = count;
        // Keep firstInstance indices into the original headers while compacting adjacent runs.
        uint32_t begin = source._batches[i].First;
        const uint32_t end = begin + source._batches[i].Count;
        auto flush = [&](uint32_t limit) {
            if (begin != limit) {
                std::memcpy(args.data() + count, source._args.data() + begin, (limit - begin) * sizeof(TerrainArgument));
                count += limit - begin;
            }
        };
        for (uint32_t j = dst.Start; j < dst.Start + dst.Items; ++j) {
            if (!outside[j]) continue;
            const auto& range = source._ranges[j];
            flush(range.First);
            begin = range.First + range.Count;
        }
        flush(end);
        dst.Count = count - dst.First;
    }
    _args = args.first(count);
    _planNs = Elapsed(start);
}

void ManagedTerrain::Measure(luciora_gpu_frame_metrics& metrics) const {
    if (_depth) {
        metrics.depth_plan_ns += _planNs;
        metrics.depth_record_ns += _recordNs;
        metrics.depth_records += _args.size();
        for (const auto& group : _batches) metrics.depth_calls += group.Count != 0;
    } else {
        metrics.terrain_plan_ns += _planNs;
        metrics.terrain_record_ns += _recordNs;
        metrics.terrain_records += _args.size();
        auto& indices = _cutout ? metrics.cutout_indices : metrics.solid_indices;
        for (const auto& arg : _args) indices += arg.Count;
        (_cutout ? metrics.cutout_records : metrics.solid_records) += _args.size();
        for (const auto& group : _batches) metrics.terrain_calls += group.Count != 0;
    }
    metrics.terrain_upload_bytes += _args.size_bytes() + _headers.size_bytes();
    for (const auto& extra : _extra) extra.Measure(metrics);
}

void ManagedTerrain::Upload(radray::RDGBuilder& graph) {
    _constants = FrameConstantBuffer(graph, std::as_bytes(std::span{&_params, 1}));
    _instances = graph.CreateDynamicBuffer({.MaxSize = _headers.size_bytes(), .Usage = radray::gpu::BufferUse::Vertex},
                                           radray::RDGUploadSource::BorrowedBytes(std::as_bytes(_headers)));
    _arguments = graph.CreateDynamicBuffer({.MaxSize = _args.size_bytes(), .Usage = radray::gpu::BufferUse::Indirect},
                                           radray::RDGUploadSource::BorrowedBytes(std::as_bytes(_args)));
    if (_compact) {
        static constexpr uint32_t kZero[4]{};
        _dummy = graph.CreateDynamicBuffer({.MaxSize = 16, .Usage = radray::gpu::BufferUse::Resource, .Alignment = 256},
                                           radray::RDGUploadSource::BorrowedBytes(std::as_bytes(std::span{kZero})));
    }
    for (size_t i = 0; i < _pageCount; ++i) _pages[i].Handle = ImportBuffer(*_pages[i].Buffer, graph);
    for (size_t i = 0; i < _batches.size(); ++i) {
        auto& batch = _batches[i];
        if (_compact) {
            if (batch.GeometrySource == i) batch.Geometry = ImportBuffer(*batch.Arena, graph);
            if (batch.DataSource == i) batch.Data = batch.Tags ? ImportBuffer(*batch.Tags, graph) : _dummy;
        } else
            batch.Data = ImportBuffer(*batch.Arena, graph);
    }
}

bool WorldRenderer::ImportIndices(radray::RDGBuilder& graph, radray::gpu::Device& device, radray::IntrusivePtr<radray::GpuBuffer>& resident, uint64_t& uploaded) {
    if (!_maxQuads) return true;
    constexpr uint64_t kQuadBytes = 6 * sizeof(uint32_t);
    if (resident && resident->GetDesc().Size >= _maxQuads * kQuadBytes) {
        _indices = graph.ImportPersistentOwned(resident);
        return true;
    }
    // VisibleScene bounds face_count by UINT32_MAX / 6. Round up without overflowing the vertex count.
    const uint32_t capacity = std::min(std::bit_ceil(_maxQuads), UINT32_MAX / 6u);
    const uint64_t bytes = capacity * kQuadBytes;
    auto buffer = radray::GpuBuffer::Create(device, {
                                                        .Size = bytes,
                                                        .Usage = radray::gpu::BufferUse::Index | radray::gpu::BufferUse::CopyDestination,
                                                    });
    if (!buffer) {
        RADRAY_ERR_LOG("Cannot allocate managed terrain quad indices ({} bytes)", bytes);
        return false;
    }
    // Older frame graphs retain their own references to the previous allocation.
    resident = buffer.Release();
    resident->GetBuffer()->SetDebugName("ManagedTerrain.QuadIndices");
    _indices = graph.ImportPersistentOwned(resident);
    graph.UploadBuffer(_indices, 0, radray::RDGUploadSource::Generated(bytes, capacity, +[](const uint32_t& quads, radray::RDGUploadWriteContext& context) noexcept { return WriteQuadIndices(context.Bytes, quads * 4); }));
    graph.MarkOutput(_indices);
    uploaded = bytes;
    return true;
}

bool WorldRenderer::SetupGraph(radray::RDGBuilder& graph, ManagedTerrain& terrain) {
    terrain.Upload(graph);
    for (auto& pass : terrain._extra) {
        if (pass._args.empty()) continue;
        const auto start = Clock::now();
        pass._instances = terrain._instances;
        pass._constants = terrain._constants;
        pass._dummy = terrain._dummy;
        pass._pages = terrain._pages;
        pass._pageCount = terrain._pageCount;
        for (size_t i = 0; i < pass._batches.size(); ++i) {
            pass._batches[i].Geometry = terrain._batches[i].Geometry;
            pass._batches[i].Data = terrain._batches[i].Data;
        }
        pass._arguments = graph.CreateDynamicBuffer({.MaxSize = pass._args.size_bytes(), .Usage = radray::gpu::BufferUse::Indirect},
                                                    radray::RDGUploadSource::BorrowedBytes(std::as_bytes(pass._args)));
        if (!pass.Depth(graph)) return false;
        pass._planNs += Elapsed(start);
    }
    return true;
}

void ManagedTerrain::Import(radray::RDGBuilder& graph, FrameTextureImports& imports) {
    _atlas.Handle = imports.ImportSample(*_atlas.Texture);
    _light.Handle = imports.ImportSample(*_light.Texture);
    if (!_world->SetupGraph(graph, *this)) RADRAY_ABORT("WorldRenderer graph setup failed");
}

template <class Builder>
void ManagedTerrain::Declare(Builder& pass) const {
    using radray::gpu::BufferSyncState;
    pass.ReadBuffer(_constants, BufferSyncState::CBuffer());
    pass.ReadBuffer(_instances, BufferSyncState::Vertex());
    pass.ReadBuffer(_arguments, BufferSyncState::Indirect());
    pass.ReadBuffer(_world->_indices, BufferSyncState::Index());
    for (size_t i = 0; i < _pageCount; ++i) pass.ReadBuffer(_pages[i].Handle, BufferSyncState::ShaderRead());
    for (size_t i = 0; i < _batches.size(); ++i) {
        const auto& batch = _batches[i];
        if (_compact && batch.GeometrySource == i) pass.ReadBuffer(batch.Geometry, BufferSyncState::Vertex());
        if (batch.DataSource == i) pass.ReadBuffer(batch.Data, BufferSyncState::ShaderRead());
    }
    if (!_depth) {
        pass.ReadTexture(_atlas.Handle);
        pass.ReadTexture(_light.Handle);
    }
}
template void ManagedTerrain::Declare(radray::RDGRasterPassBuilder&) const;
template void ManagedTerrain::Declare(radray::RDGTiledStageBuilder&) const;

bool ManagedTerrain::Depth(radray::RDGBuilder& graph) {
    auto depth = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = _targets->Width, .Height = _targets->Height, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = radray::gpu::TextureFormat::D32_FLOAT, .Usage = radray::gpu::TextureUse::DepthStencilWrite});
    graph.MarkOutput(depth);
    struct Stage {
        ManagedTerrain* Pass;
    };
    auto pass = graph.AddRasterPass(_compact ? "Depth.SodiumCompact" : "Depth.VanillaPacked", Stage{this}, [](auto& builder, Stage& data) { data.Pass->Declare(builder); }, +[](const Stage& data, radray::RDGRasterPassContext& ctx) noexcept {
            const auto area=data.Pass->_area;
            ctx.GetEncoder().SetViewport({float(area.X),float(area.Y),float(area.Width),float(area.Height),0,1});
            ctx.GetEncoder().SetScissor(area);
            return data.Pass->Record(ctx.GetEncoder()); }, +[](Stage& data, radray::RDGPrepareContext& ctx) noexcept { return data.Pass->Prepare(ctx, radray::gpu::TextureFormat::D32_FLOAT); });
    pass.SetRenderArea(_area);
    pass.SetDepthStencil(depth, radray::gpu::TextureSyncState::DepthStencilWrite(),
                         radray::gpu::LoadAction::Clear, radray::gpu::StoreAction::Store,
                         radray::gpu::LoadAction::DontCare, radray::gpu::StoreAction::Discard, {0, 0});
    return true;
}

bool ManagedTerrain::Prepare(radray::RDGPrepareContext& ctx, radray::gpu::TextureFormat depth) noexcept try {
    using radray::gpu::VertexFormat;
    using radray::gpu::VertexStepMode;
    auto& library = *_world->_shaders;
    auto* builtin = library.Builtin("luciora:terrain");
    static constexpr std::string_view kPasses[][3] = {
        {"luciora:packed", "luciora:packed_cutout", "luciora:packed_depth"},
        {"luciora:compact", "luciora:compact_cutout", "luciora:compact_depth"},
        {"luciora:compact_pages", "luciora:compact_pages_cutout", "luciora:compact_pages_depth"},
    };
    const auto name = kPasses[_indexed ? 2 : _compact ? 1
                                                      : 0][_depth ? 2 : _cutout ? 1
                                                                                : 0];
    const auto* pass = builtin ? builtin->Find(name, 0) : nullptr;
    if (!pass) return false;
    static const bool announced = []() {
        RADRAY_INFO_LOG("Luciora WorldRenderer active");
        return true;
    }();
    (void)announced;
    auto layout = library.Layout(*pass, 0).Release();
    if (!layout) return false;
    radray::GraphicsPsoKey key{};
    key.Shader = pass->Shader.GetHandle();
    key.ExplicitLayout = layout;
    key.Variant = 0;
    key.Primitive.FaceClockwise = radray::gpu::FrontFace::CW;
    key.Primitive.Cull = radray::gpu::CullMode::Back;
    if (!_depth)
        for (auto format : _targets->Formats) key.ColorTargets.push_back(radray::gpu::ColorTargetState::Default(format));
    key.DepthStencil = radray::gpu::DepthStencilState{.Format = depth, .DepthCompare = radray::gpu::CompareFunction::GreaterEqual};
    key.DepthStencil->DepthTestEnable = true;
    key.DepthStencil->DepthWriteEnable = true;
    uint32_t slot = _compact ? 1u : 0u;
    if (_compact) key.VertexLayouts.push_back({0, 20, VertexStepMode::Vertex});
    key.VertexLayouts.push_back({slot, 48, VertexStepMode::Instance});
    auto attr = [&](uint32_t binding, uint32_t offset, uint32_t location, VertexFormat format) {
        key.VertexAttributes.push_back({binding, offset, "TEXCOORD", location, format});
    };
    attr(slot, 0, 0, VertexFormat::SINT32X3);
    if (!_depth) attr(slot, 12, 1, VertexFormat::FLOAT32);
    attr(slot, 16, 2, VertexFormat::UINT32X4);
    if (_compact) {
        attr(slot, 32, 3, VertexFormat::UINT32X4);
        attr(0, 0, 4, VertexFormat::UINT32X2);
        if (!_depth) {
            attr(0, 8, 5, VertexFormat::UNORM8X4);
            attr(0, 12, 6, VertexFormat::UINT16X2);
            attr(0, 16, 7, VertexFormat::UINT8X4);
        }
    }
    _pso = library.Graphics(key, _depth ? nullptr : _targets->Stage).Get();
    if (!_pso) {
        RADRAY_ERR_LOG("World PSO {} rejected, {} vertex attributes", name, key.VertexAttributes.size());
        return false;
    }
    _instanceView = {slot, FrameVertexView(ctx.ResolveBuffer(_instances))};
    _indexView = FrameIndexView(ctx.ResolveBuffer(_world->_indices));
    _indirect = ctx.ResolveBuffer(_arguments);
    const auto& asset = *pass->Shader.Get();
    auto id = [&](const char* binding) { return asset.FindBinding(binding)->Reference.BindingId; };
    auto globals = layout->GetGroupLayout(0).Release();
    auto raw = layout->GetGroupLayout(1).Release();
    if (!globals || !raw) return false;
    FrameParameterBindings groups(ctx.GetSlot());
    auto& frame = groups.Group(0);
    frame.push_back(FrameConstantBinding(id("View"), ctx.ResolveBuffer(_constants)));
    if (!_depth) {
        auto image = [&](const Image& input, const char* texture, const char* sampler) {
            const auto& b = input.Binding;
            auto* view = GetSamplingView(ctx, *input.Texture, input.Handle, b.sampling);
            auto* state = GetTextureSampler(ctx.GetSlot().GetDevice(), b.format & 63u, b.sampling);
            if (!view || !state) return false;
            frame.push_back({id(texture), 0, view});
            frame.push_back({id(sampler), 0, state});
            return true;
        };
        if (!image(_atlas, "Atlas", "AtlasSampler") || !image(_light, "Lightmap", "LightSampler")) return false;
    }
    EnsureOrderedBindings(frame);
    _view = ctx.GetSlot().AcquireParameterSet(globals, frame).Get();
    if (!_view) return false;
    auto& data = groups.Group(1);
    radray::gpu::ShaderParameterSet* indexedSet = nullptr;
    if (_indexed) {
        const uint32_t binding = id("Pages");
        for (uint32_t i = 0; i < kPages; ++i) {
            auto slice = ctx.ResolveBuffer(i < _pageCount ? _pages[i].Handle : _dummy);
            data.push_back({binding, i, radray::gpu::ShaderBufferBinding{slice.Buffer.Get(), {slice.Offset, slice.Size}, 0}});
        }
        indexedSet = ctx.GetSlot().AcquireParameterSet(raw, data).Get();
        if (!indexedSet) {
            RADRAY_ERR_LOG("Tag page descriptor array rejected");
            return false;
        }
    }
    for (size_t i = 0; i < _batches.size(); ++i) {
        auto& batch = _batches[i];
        if (_compact) {
            if (batch.GeometrySource == i)
                batch.Vertex = {0, FrameVertexView(ctx.ResolveBuffer(batch.Geometry))};
            else
                batch.Vertex = _batches[batch.GeometrySource].Vertex;
        }
        if (batch.DataSource != i) {
            batch.Set = _batches[batch.DataSource].Set;
            continue;
        }
        if (_indexed) {
            batch.Set = indexedSet;
            continue;
        }
        auto slice = ctx.ResolveBuffer(batch.Data);
        data.clear();
        data.push_back({id("Heap"), 0, radray::gpu::ShaderBufferBinding{slice.Buffer.Get(), {slice.Offset, slice.Size & ~uint64_t(3)}, 0}});
        batch.Set = ctx.GetSlot().AcquireParameterSet(raw, data).Get();
        if (!batch.Set) return false;
    }
    return true;
} catch (...) {
    AbortUnexpectedException("ManagedTerrain::Prepare");
}

bool ManagedTerrain::Record(radray::gpu::GraphicsCommandEncoder& enc) const noexcept {
    const auto start = Clock::now();
    enc.BindGraphicsPipelineState(_pso);
    enc.BindShaderParameterSet(0, _view);
    enc.BindIndexBuffer(_indexView);
    if (!_compact) enc.BindVertexBuffers({&_instanceView, 1});
    luciora_gpu_buffer* boundArena = nullptr;
    radray::gpu::ShaderParameterSet* boundSet = nullptr;
    for (const auto& batch : _batches) {
        if (!batch.Count) continue;
        if (boundSet != batch.Set) {
            boundSet = batch.Set;
            enc.BindShaderParameterSet(1, boundSet);
        }
        if (_compact && boundArena != batch.Arena) {
            boundArena = batch.Arena;
            const radray::gpu::VertexBufferBinding vertices[] = {batch.Vertex, _instanceView};
            enc.BindVertexBuffers(vertices);
        }
        enc.DrawIndexedIndirect(_indirect.Buffer.Get(), _indirect.Offset + uint64_t(batch.First) * 20, batch.Count);
    }
    _recordNs = Elapsed(start);
    return enc.IsValid();
}
}  // namespace luciora
