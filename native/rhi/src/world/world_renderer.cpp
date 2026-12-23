#include <luciora/world/world_renderer.h>
#include <luciora/abi/exception.h>
#include <luciora/geometry/quad_indices.h>
#include <luciora/graph/frame_plan.h>
#include <luciora/pipeline/kernel_pass.h>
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
bool WorldFrameContext::Resolve(luciora_gpu_renderer* owner) {
    using radray::gpu::TextureFormat;
    auto valid = [owner](luciora_gpu_texture* value) {
        return ResolveHandle(owner, value) && value->Desc.ArrayLayers == 1 && (value->Desc.Usage & radray::gpu::TextureUse::Resource);
    };
    if (!valid(Block) || !valid(Lightmap) || !ResolveHandle(owner, Materials) || !Materials->Gpu ||
        !(Materials->Usage & LUCIORA_GPU_BUFFER_TEXEL) || !MaterialCount || MaterialCount > UINT16_MAX ||
        Materials->Size != uint64_t(MaterialCount) * 64 || Reserved || (Capabilities & ~4095u) ||
        Takeover < LUCIORA_TAKEOVER_L1_PER_DRAW || Takeover > LUCIORA_TAKEOVER_L3_EXCLUSIVE_RESIDENT ||
        (Takeover == LUCIORA_TAKEOVER_L3_EXCLUSIVE_RESIDENT) != bool(Capabilities & LUCIORA_CAP_RESIDENT_360_SCENE)) return false;
    auto companion = [&](luciora_gpu_texture* image, uint32_t flag) {
        if (!image) return !(Capabilities & flag);
        return (Capabilities & flag) && valid(image) && image->Desc.Format == TextureFormat::RGBA8_UNORM &&
               image->Desc.Width == Block->Desc.Width && image->Desc.Height == Block->Desc.Height &&
               image->Desc.MipLevels == Block->Desc.MipLevels;
    };
    if (!companion(Normal, LUCIORA_CAP_COMPANION_NORMAL) || !companion(Specular, LUCIORA_CAP_COMPANION_SPECULAR)) return false;
    if (!Lut) return !LutWidth && !LutHeight && !(Capabilities & LUCIORA_CAP_ATLAS_MATERIAL_LUT);
    return (Capabilities & LUCIORA_CAP_ATLAS_MATERIAL_LUT) && valid(Lut) && Lut->Desc.Format == TextureFormat::R16_UINT &&
           Lut->Desc.Width == LutWidth && Lut->Desc.Height == LutHeight && Lut->Desc.MipLevels == 1;
}

const WorldFrameContext& WorldRenderer::Context() const noexcept { return _context; }
const luciora_world_view_desc& WorldRenderer::View() const noexcept { return _view; }
std::span<const VisibleLayer> WorldRenderer::Layers() const noexcept { return _layers; }
uint32_t WorldRenderer::DepthViews() const noexcept { return _views; }
void WorldRenderer::RequireQuads(uint32_t count) noexcept { _maxQuads = std::max(_maxQuads, count); }
radray::RDGBufferHandle WorldRenderer::Indices() const noexcept { return _indices; }

bool WorldRenderer::Capture(std::pmr::memory_resource& memory, std::span<const radray::byte> bytes, VisibleScene& scene, luciora_gpu_renderer* owner, RhiPipelineLibrary& shaders) {
    RADRAY_PROFILE_SCOPE_N("Luciora.WorldRenderer.Capture");
    struct Header {
        uint32_t Opcode, Size;
        uint64_t Epoch;
        uint32_t Resources, Updated, Visible, Removed;
        luciora_world_view_desc View;
        uint32_t Options;
        WorldFrameContext Context;
    } header{};
    static_assert(sizeof(Header) == 368 && sizeof(Resource) == 16);
    if (bytes.size() < sizeof(header)) return false;
    std::memcpy(&header, bytes.data(), sizeof(header));
    const uint64_t extent = sizeof(header) + uint64_t(header.Resources) * sizeof(Resource) + header.Updated + header.Visible + header.Removed;
    if (((extent + 7) & ~uint64_t(7)) != bytes.size() || header.Updated % sizeof(luciora_terrain_section_desc) || header.Visible % 4 || header.Removed % 4 ||
        (header.Options & 255) > 4 || (header.Options & ~511u)) return false;
    _context = header.Context;
    if (!_context.Resolve(owner)) {
        RADRAY_ERR_LOG("Invalid world atlas, material table or takeover descriptor");
        return false;
    }
    _views = header.Options & 255;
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
    const auto layer = (mark.Layer & 3u) - 1;
    if (layer > 1 || (targets.Formats.size() != 1 &&
                      !(targets.Formats.size() == 2 && targets.Formats[0] == radray::gpu::TextureFormat::RGBA16_FLOAT &&
                        targets.Formats[1] == radray::gpu::TextureFormat::R8_UNORM))) return false;
    if (_drawn & (1u << layer)) return true;
    wire::Draw draw{};
    if (!wire::ReadRasterHeader(bytes, draw)) return false;
    auto& pass = FrameArray<ManagedTerrain>(memory, 1).front();
    pass._params.ExtendedColor = (mark.Layer & 4u) != 0;
    pass._area = area;
    pass._targets = &targets;
    for (uint32_t i = 0; i < draw.Bindings; ++i) {
        wire::Binding b{};
        std::memcpy(&b, bytes.data() + sizeof(draw) + i * sizeof(b), sizeof(b));
        if (b.Kind != 5) continue;
        const uint32_t route = (b.Routing << 16) | b.Slot;
        auto* image = route == mark.Atlas ? &pass._atlas : route == mark.Light ? &pass._light
                                                                               : nullptr;
        if (!image) continue;
        image->Binding = b;
        image->Texture = ResolveHandle(owner, reinterpret_cast<luciora_gpu_texture*>(b.Resource));
    }
    if (!pass._atlas.Texture || !pass._light.Texture) return false;
    _drawn |= 1u << layer;
    if (!pass.Create(memory, *this, layer)) return false;
    if (pass._args.empty() && pass._items.empty()) return true;
    pass._extra = FrameArray<ManagedTerrain>(memory, _views);
    uint32_t rotation = 0;
    for (auto& depth : pass._extra) {
        depth._area = area;
        depth._targets = &targets;
        depth.Cull(memory, pass, rotation++);
    }
    result = &pass;
    return true;
}

bool ManagedTerrain::Create(std::pmr::memory_resource& memory, WorldRenderer& world, uint32_t layer) {
    RADRAY_PROFILE_SCOPE_N("Luciora.WorldRenderer.Pack");
    _world = &world;
    const auto start = Clock::now();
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
        uint32_t Group;
    };

    auto entries = Scratch<Entry>(memory, world._layers.size());
    size_t n = 0;
    uint32_t maxQuads = 0;
    std::pmr::vector<Batch> batches(&memory);
    const size_t width = world._resources.size() + 1;
    auto groups = FrameArray<uint32_t>(memory, width);
    for (const auto& item : world._layers) {
        const auto& desc = *item.Layer;
        if (desc.layer != layer) continue;

        const auto arenaId = world.ResourceIndex(desc.heap_resource_id);
        auto* arena = arenaId ? world._resources[arenaId - 1].Buffer : nullptr;
        if (!arena || !BufferContainsRange(*arena, desc.byte_offset, desc.byte_size) || desc.index_resource_id) return false;
        auto& id = groups[arenaId];
        if (!id) {
            batches.emplace_back().Arena = arena;
            id = uint32_t(batches.size());
        }
        const auto group = id - 1;
        ++batches[group].Count;
        entries[n++] = {&item, group};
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
    const bool compute = n <= 65535 * 64 && n * LUCIORA_BUCKET_COUNT <= world._shaders->IndirectDrawLimit();
    if (world._views && !compute) {
        _ranges = Scratch<Range>(memory, n);
        _bounds = Scratch<FrustumBlock>(memory, (n + FrustumBlock::Width - 1) / FrustumBlock::Width);
        _bounds.back() = {};
    }
    for (const auto& entry : entries.first(n)) {
        auto& group = _batches[entry.Group];
        sorted[group.First + group.Count++] = entry;
    }
    if (compute) {
        _items = Scratch<compiler::CullItem>(memory, n);
        _headers = Scratch<TerrainHeader>(memory, n);
        _cullView = {Frustum::From(view).Planes, uint32_t(n), {}};
        // The counter prefix is followed by four disjoint worst-case argument ranges per heap.
        uint32_t arguments = uint32_t(_batches.size()) * 16;
        uint32_t counter = 0;
        for (auto& batch : _batches) {
            batch.Counter = counter;
            batch.Arguments = arguments;
            batch.BinStride = batch.Count * LUCIORA_BUCKET_COUNT * sizeof(TerrainArgument);
            arguments += batch.BinStride * 4;
            counter += 16;
            for (uint32_t i = batch.First; i < batch.First + batch.Count; ++i) {
                auto& src = *sorted[i].Item;
                if (!VisibleScene::Subdraw(src, 0, _headers[i])) return false;
                auto& dst = _items[i];
                dst.Counter = batch.Counter;
                dst.Arguments = batch.Arguments;
                dst.BinStride = batch.BinStride;
                for (unsigned a = 0; a < 3; ++a) {
                    const float origin = float(int64_t(src.Section->origin[a]) - view.camera_block[a]) - view.camera_fraction[a];
                    dst.Min[a] = origin + src.Section->min_xyz[a];
                    dst.Max[a] = origin + src.Section->max_xyz[a];
                }
                for (uint32_t j = 0; j < LUCIORA_BUCKET_COUNT; ++j) dst.Quads[j] = src.Layer->buckets[j].quad_count;
            }
        }
        world._maxQuads = std::max(world._maxQuads, maxQuads);
        _planNs = Elapsed(start);
        return true;
    }
    const size_t capacity = n * (layer != LUCIORA_TRANSLUCENT ? LUCIORA_BUCKET_COUNT : 1);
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

void ManagedTerrain::Cull(std::pmr::memory_resource& memory, const ManagedTerrain& source, uint32_t rotation) {
    RADRAY_PROFILE_SCOPE_N("Luciora.WorldRenderer.DepthCull");
    const auto start = Clock::now();
    _world = source._world;
    _params = source._params;
    _depth = true;
    _batches = FrameArray<Batch>(memory, source._batches.size());
    if (!source._items.empty()) {
        std::copy(source._batches.begin(), source._batches.end(), _batches.begin());
        _items = source._items;
        auto view = _world->_view;
        for (uint32_t turn = 0; turn < rotation; ++turn) {
            for (int j = 0; j < 4; ++j) {
                float x = view.view_rotation[j];
                view.view_rotation[j] = view.view_rotation[8 + j];
                view.view_rotation[8 + j] = -x;
            }
        }
        std::copy_n(view.view_rotation, 16, _params.Rotation);
        _cullView = {Frustum::From(view).Planes, uint32_t(_items.size()), {}};
        _planNs = Elapsed(start);
        return;
    }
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
    const auto records = _args.size() + _items.size();
    const auto calls = _items.empty() ? 1u : 4u;
    if (_depth) {
        metrics.depth_plan_ns += _planNs;
        metrics.depth_record_ns += _recordNs;
        metrics.depth_records += records;
        for (const auto& group : _batches) metrics.depth_calls += group.Count ? calls : 0;
    } else {
        metrics.terrain_plan_ns += _planNs;
        metrics.terrain_record_ns += _recordNs;
        metrics.terrain_records += records;
        auto& indices = _cutout ? metrics.cutout_indices : metrics.solid_indices;
        for (const auto& arg : _args) indices += arg.Count;
        (_cutout ? metrics.cutout_records : metrics.solid_records) += records;
        for (const auto& group : _batches) metrics.terrain_calls += group.Count ? calls : 0;
    }
    if (!_depth) metrics.terrain_upload_bytes += _items.size_bytes();
    metrics.terrain_upload_bytes += _args.size_bytes() + _headers.size_bytes();
    for (const auto& extra : _extra) extra.Measure(metrics);
}

void ManagedTerrain::Upload(radray::RDGBuilder& graph) {
    _constants = FrameConstantBuffer(graph, std::as_bytes(std::span{&_params, 1}));
    _instances = graph.CreateDynamicBuffer({.MaxSize = _headers.size_bytes(), .Usage = radray::gpu::BufferUse::Vertex},
                                           radray::RDGUploadSource::BorrowedBytes(std::as_bytes(_headers)));
    if (!_items.empty())
        _sections = graph.CreateDynamicBuffer({.MaxSize = _items.size_bytes(), .Usage = radray::gpu::BufferUse::Resource, .Alignment = 256},
                                              radray::RDGUploadSource::BorrowedBytes(std::as_bytes(_items)));
    for (auto& batch : _batches) batch.Data = ImportBuffer(*batch.Arena, graph);
}

bool ManagedTerrain::Commands(radray::RDGBuilder& graph) {
    using radray::gpu::BufferUse;
    if (_items.empty()) {
        _arguments = graph.CreateDynamicBuffer({.MaxSize = _args.size_bytes(), .Usage = BufferUse::Indirect},
                                               radray::RDGUploadSource::BorrowedBytes(std::as_bytes(_args)));
        return true;
    }
    auto& library = *_world->_shaders;
    const auto* program = library.Builtin("luciora:world_cull");
    const auto* pass = program ? program->Find("luciora:cull", 0) : nullptr;
    if (!pass) return false;
    const auto& last = _batches.back();
    _arguments = graph.CreateBuffer({.Size = last.Arguments + 4 * last.BinStride,
                                     .Usage = BufferUse::UnorderedAccess | BufferUse::CopyDestination | BufferUse::Indirect});
    graph.UploadBuffer(_arguments, 0, radray::RDGUploadSource::Generated(_batches.size() * 16, 0u, +[](const uint32_t&, radray::RDGUploadWriteContext& ctx) noexcept {
        std::fill(ctx.Bytes.begin(), ctx.Bytes.end(), radray::byte{});
        return true; }));
    KernelPass::Binding bindings[] = {
        {.Name = "CullView", .Buffer = FrameConstantBuffer(graph, std::as_bytes(std::span{&_cullView, 1}))},
        {.Name = "Sections", .Buffer = _sections},
        {.Name = "Commands", .Buffer = _arguments, .ReadWrite = true}};
    auto kernel = KernelPass::Create(library, *pass, 0, bindings);
    return kernel && std::move(*kernel).AddCompute(graph, "World.Cull", {(_cullView.Count + 63) / 64, 1, 1});
}

bool WorldRenderer::ImportIndices(radray::RDGBuilder& graph, radray::gpu::Device& device, radray::IntrusivePtr<radray::GpuBuffer>& resident, uint64_t& uploaded) {
    if (!_maxQuads) return true;
    if (resident && resident->GetDesc().Size >= _maxQuads * kQuadIndexBytes) {
        _indices = graph.ImportPersistentOwned(resident);
        return true;
    }
    // VisibleScene bounds face_count by UINT32_MAX / 6. Round up without overflowing the vertex count.
    const uint32_t capacity = std::min(std::bit_ceil(_maxQuads), UINT32_MAX / 6u);
    const uint64_t bytes = capacity * kQuadIndexBytes;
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
    graph.UploadBuffer(_indices, 0, radray::RDGUploadSource::Generated(bytes, capacity, +[](const uint32_t& quads, radray::RDGUploadWriteContext& context) noexcept { return WriteQuadIndices(context.Bytes, quads); }));
    graph.MarkOutput(_indices);
    uploaded = bytes;
    return true;
}

bool WorldRenderer::SetupGraph(radray::RDGBuilder& graph, ManagedTerrain& terrain) {
    terrain.Upload(graph);
    if (!terrain.Commands(graph)) return false;
    uint32_t view = 0;
    for (auto& pass : terrain._extra) {
        auto index = view++;
        if (pass._args.empty() && pass._items.empty()) continue;
        const auto start = Clock::now();
        pass._instances = terrain._instances;
        pass._sections = terrain._sections;
        pass._constants = pass._items.empty() ? terrain._constants : FrameConstantBuffer(graph, std::as_bytes(std::span{&pass._params, 1}));
        for (size_t i = 0; i < pass._batches.size(); ++i) {
            pass._batches[i].Data = terrain._batches[i].Data;
        }
        if (!pass.Commands(graph) || !pass.Depth(graph, index)) return false;
        pass._planNs += Elapsed(start);
    }
    return true;
}

void ManagedTerrain::Import(radray::RDGBuilder&, FrameTextureImports& imports) {
    _atlas.Handle = imports.ImportSample(*_atlas.Texture);
    _light.Handle = imports.ImportSample(*_light.Texture);
}

template <class Builder>
void ManagedTerrain::Declare(Builder& pass) const {
    using radray::gpu::BufferSyncState;
    pass.ReadBuffer(_constants, BufferSyncState::CBuffer());
    pass.ReadBuffer(_instances, BufferSyncState::Vertex());
    pass.ReadBuffer(_arguments, BufferSyncState::Indirect());
    pass.ReadBuffer(_world->_indices, BufferSyncState::Index());
    for (size_t i = 0; i < _batches.size(); ++i) {
        const auto& batch = _batches[i];
        pass.ReadBuffer(batch.Data, BufferSyncState::ShaderRead());
    }
    if (!_depth) {
        pass.ReadTexture(_atlas.Handle);
        pass.ReadTexture(_light.Handle);
    }
}
template void ManagedTerrain::Declare(radray::RDGRasterPassBuilder&) const;
template void ManagedTerrain::Declare(radray::RDGTiledStageBuilder&) const;

radray::RDGTextureHandle WorldRenderer::DepthTarget(radray::RDGBuilder& graph, uint32_t view, uint32_t width, uint32_t height) {
    auto& depth = _depthTargets[view];
    if (!depth.IsValid()) {
        depth = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D, .Width = width, .Height = height, .DepthOrArraySize = 1, .MipLevels = 1, .SampleCount = 1, .Format = radray::gpu::TextureFormat::D32_FLOAT, .Usage = radray::gpu::TextureUse::DepthStencilWrite});
        graph.AddClearDepthStencil(depth, {0, 0}, true, false);
        graph.MarkOutput(depth);
    }
    return depth;
}

bool ManagedTerrain::Depth(radray::RDGBuilder& graph, uint32_t view) {
    auto depth = _world->DepthTarget(graph, view, _targets->Width, _targets->Height);
    struct Stage {
        ManagedTerrain* Pass;
    };
    auto pass = graph.AddRasterPass("Depth.VanillaPacked", Stage{this}, [](auto& builder, Stage& data) { data.Pass->Declare(builder); }, +[](const Stage& data, radray::RDGRasterPassContext& ctx) noexcept {
            const auto area=data.Pass->_area;
            ctx.GetEncoder().SetViewport({float(area.X),float(area.Y),float(area.Width),float(area.Height),0,1});
            ctx.GetEncoder().SetScissor(area);
            return data.Pass->Record(ctx.GetEncoder()); }, +[](Stage& data, radray::RDGPrepareContext& ctx) noexcept { return data.Pass->Prepare(ctx, radray::gpu::TextureFormat::D32_FLOAT); });
    pass.SetRenderArea(_area);
    pass.SetDepthStencil(depth, radray::gpu::TextureSyncState::DepthStencilWrite(),
                         radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store,
                         radray::gpu::LoadAction::DontCare, radray::gpu::StoreAction::Discard, {0, 0});
    return true;
}

bool ManagedTerrain::Prepare(radray::RDGPrepareContext& ctx, radray::gpu::TextureFormat depth) noexcept try {
    using radray::gpu::VertexFormat;
    using radray::gpu::VertexStepMode;
    auto& library = *_world->_shaders;
    auto* builtin = library.Builtin("luciora:terrain");
    const auto name = _depth ? "luciora:packed_depth" : _targets->Formats.size() == 2 ? (_cutout ? "luciora:packed_cutout_hdr" : "luciora:packed_hdr")
                                                                                      : (_cutout ? "luciora:packed_cutout" : "luciora:packed");
    const auto* pass = builtin ? builtin->Find(name, 0) : nullptr;
    if (!pass) return false;
    static const bool announced = []() {
        RADRAY_INFO_LOG("Luciora WorldRenderer active");
        return true;
    }();
    (void)announced;
    auto layout = library.Layout(*pass, 0).Release();
    if (!layout) return false;
    RhiGraphicsKey key{};
    key.Shader = pass->Shader.get();
    key.ExplicitLayout = layout;
    key.Variant = 0;
    key.Primitive.FaceClockwise = radray::gpu::FrontFace::CW;
    key.Primitive.Cull = radray::gpu::CullMode::Back;
    if (!_depth)
        for (auto format : _targets->Formats) key.ColorTargets.push_back(radray::gpu::ColorTargetState::Default(format));
    key.DepthStencil = radray::gpu::DepthStencilState{.Format = depth, .DepthCompare = radray::gpu::CompareFunction::GreaterEqual};
    key.DepthStencil->DepthTestEnable = true;
    key.DepthStencil->DepthWriteEnable = true;
    constexpr uint32_t kSlot = 0;
    key.VertexLayouts.push_back({kSlot, sizeof(TerrainHeader), VertexStepMode::Instance});
    auto attr = [&](uint32_t binding, uint32_t offset, uint32_t location, VertexFormat format) {
        key.VertexAttributes.push_back({binding, offset, "TEXCOORD", location, format});
    };
    attr(kSlot, 0, 0, VertexFormat::SINT32X3);
    if (!_depth) attr(kSlot, 12, 1, VertexFormat::FLOAT32);
    attr(kSlot, 16, 2, VertexFormat::UINT32X2);
    _pso = library.Graphics(key, _depth ? nullptr : _targets->Stage).Get();
    if (!_pso) {
        RADRAY_ERR_LOG("World PSO {} rejected, {} vertex attributes", name, key.VertexAttributes.size());
        return false;
    }
    _instanceView = {kSlot, FrameVertexView(ctx.ResolveBuffer(_instances))};
    _indexView = FrameIndexView(ctx.ResolveBuffer(_world->_indices));
    _indirect = ctx.ResolveBuffer(_arguments);
    const auto& asset = *pass->Shader;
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
            auto* view = GetSamplingView(ctx, *input.Texture, input.Handle, b.Sampling);
            auto* state = GetTextureSampler(ctx.GetSlot().GetDevice(), b.Format & 63u, b.Sampling);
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
    for (auto& batch : _batches) {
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
    enc.BindVertexBuffers({&_instanceView, 1});
    radray::gpu::ShaderParameterSet* boundSet = nullptr;
    for (const auto& batch : _batches) {
        if (!batch.Count) continue;
        if (boundSet != batch.Set) {
            boundSet = batch.Set;
            enc.BindShaderParameterSet(1, boundSet);
        }
        if (_items.empty()) {
            enc.DrawIndexedIndirect(_indirect.Buffer.Get(), _indirect.Offset + uint64_t(batch.First) * 20, batch.Count);
        } else {
            for (uint32_t bin = 0; bin < 4; ++bin) {
                enc.DrawIndexedIndirectCount(_indirect.Buffer.Get(), _indirect.Offset + batch.Arguments + bin * batch.BinStride,
                                             _indirect.Buffer.Get(), _indirect.Offset + batch.Counter + bin * 4, batch.Count * LUCIORA_BUCKET_COUNT);
            }
        }
    }
    _recordNs = Elapsed(start);
    return enc.IsValid();
}
}  // namespace luciora
