#include <luciora/world/world_renderer.h>
#include <luciora/abi/exception.h>
#include <luciora/geometry/quad_indices.h>
#include <luciora/graph/frame_plan.h>
#include <luciora/pipeline/raster_records.h>
#include <radray/logger.h>
#include <radray/profiler.h>
#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>

namespace luciora {
namespace {
using Clock = std::chrono::steady_clock;
uint64_t Elapsed(Clock::time_point start) {
    return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count());
}
template <size_t N>
bool FiniteArray(const float (&values)[N]) noexcept {
    for (float v : values) {
        if (!std::isfinite(v)) return false;
    }
    return true;
}
bool ValidDirectionOrZero(const float (&dir)[3]) noexcept {
    if (!FiniteArray(dir)) return false;
    const double normSq = double(dir[0]) * dir[0] + double(dir[1]) * dir[1] + double(dir[2]) * dir[2];
    return normSq == 0.0 || std::abs(std::sqrt(normSq) - 1.0) <= 0.02;
}
bool ValidEnvironment(const luciora_environment_desc& env) noexcept {
    return env.struct_size == sizeof(env) && env.reserved == 0 && (env.dimension_flags & ~0xfu) == 0 &&
           env.camera_medium <= LUCIORA_MEDIUM_POWDER_SNOW && env.has_temporal_history <= 1 &&
           ValidDirectionOrZero(env.sun_direction) && ValidDirectionOrZero(env.moon_direction) &&
           FiniteArray(env.sky_base_color) && std::isfinite(env.celestial_angle) &&
           (env.rain_level >= 0.0f && env.rain_level <= 1.0f) &&
           (env.thunder_level >= 0.0f && env.thunder_level <= 1.0f) &&
           FiniteArray(env.unjittered_projection) && FiniteArray(env.prev_unjittered_projection) &&
           FiniteArray(env.prev_view_rotation) && FiniteArray(env.prev_camera_delta) &&
           FiniteArray(env.jitter_ndc);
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
const luciora_environment_desc& WorldRenderer::Environment() const noexcept { return _environment; }
bool WorldRenderer::HasEnvironment() const noexcept { return _hasEnvironment; }
std::span<const VisibleLayer> WorldRenderer::Layers() const noexcept { return _layers; }
uint32_t WorldRenderer::DepthViews() const noexcept { return _views; }
bool WorldRenderer::Ordered() const noexcept { return _ordered; }

bool WorldRenderer::Complete() const noexcept {
    return !_ordered || (_drawn & (1u << LUCIORA_TRANSLUCENT)) ||
           std::ranges::none_of(_layers, [](const VisibleLayer& item) { return item.Layer->layer == LUCIORA_TRANSLUCENT; });
}

void WorldRenderer::RequireQuads(uint32_t count) noexcept { _maxQuads = std::max(_maxQuads, count); }
radray::RDGBufferHandle WorldRenderer::Indices() const noexcept { return _indices; }

bool WorldRenderer::Capture(std::pmr::memory_resource& memory, std::span<const radray::byte> bytes, VisibleScene& scene, luciora_gpu_renderer* owner, RhiPipelineLibrary& shaders) {
    RADRAY_PROFILE_SCOPE_N("Luciora.WorldRenderer.Capture");
    enum class SceneTag : uint32_t {
        CoreView = 1,
        ResourceTable = 2,
        SectionDelta = 3,
        Environment = 4
    };
    struct Envelope {
        uint32_t Opcode, TotalSize;
        uint64_t Epoch;
        uint32_t Options, ChunkCount;
        int64_t Now, Fade;
    } envelope{};
    struct ChunkHeader {
        uint32_t Tag, PayloadBytes;
    };
    static_assert(sizeof(Envelope) == 40 && sizeof(ChunkHeader) == 8 && sizeof(Resource) == 16);
    if (bytes.size() < sizeof(envelope)) return false;
    std::memcpy(&envelope, bytes.data(), sizeof(envelope));
    if (envelope.TotalSize != bytes.size() || (bytes.size() % 8) != 0 ||
        (envelope.Options & 255) > 4 || (envelope.Options & ~1023u)) return false;
    _views = envelope.Options & 255;
    _now = envelope.Now;
    _fade = envelope.Fade;
    _rgss = (envelope.Options & 256u) != 0;
    _ordered = (envelope.Options & 512u) != 0;
    _shaders = &shaders;
    _hasEnvironment = false;
    _environment = {};

    bytes = bytes.subspan(sizeof(envelope));
    bool hasCore = false;
    bool hasResources = false;
    bool hasDelta = false;
    std::span<const radray::byte> deltaPayload;
    for (uint32_t i = 0; i < envelope.ChunkCount; ++i) {
        if (bytes.size() < sizeof(ChunkHeader)) return false;
        ChunkHeader chunk{};
        std::memcpy(&chunk, bytes.data(), sizeof(chunk));
        bytes = bytes.subspan(sizeof(chunk));
        const uint64_t aligned = (uint64_t(chunk.PayloadBytes) + 7u) & ~uint64_t(7u);
        if (aligned > bytes.size()) return false;
        const auto payload = bytes.first(chunk.PayloadBytes);
        bytes = bytes.subspan(size_t(aligned));
        switch (SceneTag(chunk.Tag)) {
            case SceneTag::CoreView: {
                if (hasCore || payload.size() != 336) return false;
                std::memcpy(&_view, payload.data(), sizeof(_view));
                std::memcpy(&_context, payload.data() + 264, sizeof(_context));
                if (!_context.Resolve(owner)) {
                    RADRAY_ERR_LOG("Invalid world atlas, material table or takeover descriptor");
                    return false;
                }
                if (_ordered && _context.Takeover != LUCIORA_TAKEOVER_L3_EXCLUSIVE_RESIDENT) return false;
                hasCore = true;
                break;
            }
            case SceneTag::ResourceTable: {
                if (hasResources || payload.size() % sizeof(Resource) != 0) return false;
                const size_t count = payload.size() / sizeof(Resource);
                auto resources = FrameArray<Resource>(memory, count);
                for (size_t rIdx = 0; rIdx < count; ++rIdx) {
                    auto& r = resources[rIdx];
                    std::memcpy(&r, payload.data() + rIdx * sizeof(Resource), sizeof(r));
                    r.Buffer = ResolveHandle(owner, r.Buffer);
                    if (!r.Id || !r.Buffer || !r.Buffer->Gpu || IsReadbackBuffer(*r.Buffer)) return false;
                }
                _resources = resources;
                _resourceSlots = FrameArray<uint32_t>(memory, std::bit_ceil(2 * resources.size() + 1));
                const size_t mask = _resourceSlots.size() - 1;
                for (uint32_t rIdx = 0; rIdx < resources.size(); ++rIdx) {
                    size_t slot = resources[rIdx].Id & mask;
                    while (_resourceSlots[slot]) {
                        if (resources[_resourceSlots[slot] - 1].Id == resources[rIdx].Id) return false;
                        slot = (slot + 1) & mask;
                    }
                    _resourceSlots[slot] = rIdx + 1;
                }
                hasResources = true;
                break;
            }
            case SceneTag::SectionDelta: {
                if (hasDelta || payload.size() < 16) return false;
                deltaPayload = payload;
                hasDelta = true;
                break;
            }
            case SceneTag::Environment: {
                if (_hasEnvironment || payload.size() != sizeof(_environment)) return false;
                std::memcpy(&_environment, payload.data(), sizeof(_environment));
                if (!ValidEnvironment(_environment)) return false;
                _hasEnvironment = true;
                break;
            }
            default:
                RADRAY_ERR_LOG("Unknown Scene TLV chunk tag {}", chunk.Tag);
                return false;
        }
    }
    if (!bytes.empty() || !hasCore || !hasResources || !hasDelta) return false;
    uint32_t updatedBytes{}, visibleBytes{}, removedBytes{}, deltaReserved{};
    std::memcpy(&updatedBytes, deltaPayload.data(), 4);
    std::memcpy(&visibleBytes, deltaPayload.data() + 4, 4);
    std::memcpy(&removedBytes, deltaPayload.data() + 8, 4);
    std::memcpy(&deltaReserved, deltaPayload.data() + 12, 4);
    if (deltaReserved || 16ull + updatedBytes + visibleBytes + removedBytes != deltaPayload.size() ||
        updatedBytes % sizeof(luciora_terrain_section_desc) || visibleBytes % 4 || removedBytes % 4) return false;
    const auto* cursor = deltaPayload.data() + 16;
    auto updates = std::span{reinterpret_cast<const luciora_terrain_section_desc*>(cursor), updatedBytes / sizeof(luciora_terrain_section_desc)};
    cursor += updatedBytes;
    auto visible = std::span{reinterpret_cast<const uint32_t*>(cursor), visibleBytes / 4};
    cursor += visibleBytes;
    auto removed = std::span{reinterpret_cast<const uint32_t*>(cursor), removedBytes / 4};
    if (!scene.Apply(envelope.Epoch, _view, removed, updates, visible)) {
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
    if (layer >= LUCIORA_LAYER_COUNT) return false;
    if (layer == LUCIORA_TRANSLUCENT && (!_ordered || targets.Stage)) return false;
    if (_drawn & (1u << layer)) return layer != LUCIORA_TRANSLUCENT;
    wire::Draw draw{};
    if (!wire::ReadRasterHeader(bytes, draw) || draw.Kind != 3 || !draw.Count) return false;
    auto& pass = FrameArray<ManagedTerrain>(memory, 1).front();
    pass._params.ExtendedColor = (mark.Layer & 4u) != 0;
    pass._area = area;
    pass._targets = &targets;
    const std::array routes{mark.Sky, mark.Clouds, mark.CloudsDepth, mark.Water};
    for (uint32_t i = 0; i < draw.Bindings; ++i) {
        wire::Binding b{};
        std::memcpy(&b, bytes.data() + sizeof(draw) + i * sizeof(b), sizeof(b));
        if (b.Kind != 5) continue;
        const uint32_t route = (b.Routing << 16) | b.Slot;
        auto* image = route == mark.Atlas ? &pass._atlas : route == mark.Light ? &pass._light
                                                                               : nullptr;
        for (size_t j = 0; j < routes.size(); ++j) {
            if (routes[j] != UINT32_MAX && route == routes[j]) image = &pass._background[j];
        }
        if (!image) continue;
        if (image->Texture) return false;
        image->Binding = b;
        image->Texture = ResolveHandle(owner, reinterpret_cast<luciora_gpu_texture*>(b.Resource));
    }
    if (!pass._atlas.Texture || !pass._light.Texture) return false;
    for (size_t j = 0; j < routes.size(); ++j) {
        if (routes[j] == UINT32_MAX) continue;
        if (!pass._background[j].Texture) return false;
        pass._params.Features |= 1u << j;
    }
    if ((mark.Clouds == UINT32_MAX) != (mark.CloudsDepth == UINT32_MAX) ||
        (mark.Clouds != UINT32_MAX && mark.Sky == UINT32_MAX)) return false;
    _drawn |= 1u << layer;
    if (!pass.Create(memory, *this, layer)) return false;
    if (pass._args.empty()) return layer != LUCIORA_TRANSLUCENT;
    if (layer != LUCIORA_TRANSLUCENT) pass._extra = FrameArray<ManagedTerrain>(memory, _views);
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
    _layer = layer;
    const auto start = Clock::now();
    const auto& view = world._view;
    std::copy_n(view.projection, 16, _params.Projection);
    std::copy_n(view.view_rotation, 16, _params.Rotation);
    std::copy_n(view.camera_block, 3, _params.Camera);
    std::copy_n(view.camera_fraction, 3, _params.Fraction);
    std::copy_n(view.fog_color, 4, _params.Color);
    std::copy_n(view.fog_distances, 4, _params.Fog);
    _cutout = layer == LUCIORA_CUTOUT;
    _translucent = layer == LUCIORA_TRANSLUCENT;
    _params.Cutoff = _translucent ? 0.1f : _cutout ? 0.5f
                                                   : 0.0f;
    _params.UseRgss = world._rgss;
    _params.Pixel[0] = 1.0f / float(_atlas.Texture->Desc.Width);
    _params.Pixel[1] = 1.0f / float(_atlas.Texture->Desc.Height);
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
    for (size_t i = 0; i < world._layers.size(); ++i) {
        const auto& item = world._layers[_translucent ? world._layers.size() - 1 - i : i];
        const auto& desc = *item.Layer;
        if (desc.layer != layer) continue;

        const auto arenaId = world.ResourceIndex(desc.heap_resource_id);
        auto* arena = arenaId ? world._resources[arenaId - 1].Buffer : nullptr;
        if (!arena || !(arena->Usage & LUCIORA_GPU_BUFFER_TEXEL) || !BufferContainsRange(*arena, desc.byte_offset, desc.byte_size)) return false;
        auto& id = groups[arenaId];
        if (_translucent) {
            const auto indexId = world.ResourceIndex(desc.index_resource_id);
            auto* index = indexId ? world._resources[indexId - 1].Buffer : nullptr;
            if (!index || !(index->Usage & LUCIORA_GPU_BUFFER_INDEX) || desc.index_count != desc.face_count * 6 ||
                !BufferContainsRange(*index, desc.index_byte_offset, desc.index_byte_size)) return false;
            const auto stride = desc.index_byte_size / desc.index_count;
            if ((stride != 2 && stride != 4) || desc.index_byte_size % desc.index_count || desc.index_byte_offset % stride) return false;
            // Reverse both vanilla group and draw order. Never join nonadjacent runs, even on the same page.
            if (batches.empty() || batches.back().Arena != arena || batches.back().IndexArena != index || batches.back().IndexStride != stride) {
                auto& batch = batches.emplace_back();
                batch.Arena = arena;
                batch.IndexArena = index;
                batch.IndexStride = uint32_t(stride);
            }
            id = uint32_t(batches.size());
        } else if (desc.index_resource_id) {
            return false;
        } else if (!id) {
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
    if (!_translucent && world._views) {
        _ranges = Scratch<Range>(memory, n);
        _bounds = Scratch<FrustumBlock>(memory, (n + FrustumBlock::Width - 1) / FrustumBlock::Width);
        _bounds.back() = {};
    }
    // Pack one indirect stream per page in the order supplied by the main view.
    for (const auto& entry : entries.first(n)) {
        auto& group = _batches[entry.Group];
        sorted[group.First + group.Count++] = entry;
    }
    const size_t capacity = _translucent ? n : n * LUCIORA_BUCKET_COUNT;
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
            if (count + length > capacity || (_translucent && length != 1)) return false;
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
                headers[count].Visibility = VisibleScene::Visibility(item->Section->fade_start_ms, world._now, world._fade);
                ++count;
            }
        }
        group.Count = count - group.First;
    }
    _headers = headers.first(count);
    _args = args.first(count);
    if (!_translucent && count) world._maxQuads = std::max(world._maxQuads, maxQuads);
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
    const auto view = DepthView(_world->_view, rotation);
    std::copy_n(view.view_rotation, 16, _params.Rotation);
    auto outside = Scratch<uint32_t>(memory, source._ranges.size());
    Frustum::From(view).Cull(source._bounds, outside);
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
    const auto records = _args.size();
    if (_depth) {
        metrics.depth_plan_ns += _planNs;
        metrics.depth_record_ns += _recordNs;
        metrics.depth_records += records;
        for (const auto& group : _batches) metrics.depth_calls += group.Count != 0;
    } else {
        metrics.terrain_plan_ns += _planNs;
        metrics.terrain_record_ns += _recordNs;
        metrics.terrain_records += records;
        auto& indices = _translucent ? metrics.translucent_indices : _cutout ? metrics.cutout_indices
                                                                             : metrics.solid_indices;
        for (const auto& arg : _args) indices += arg.Count;
        (_translucent ? metrics.translucent_records : _cutout ? metrics.cutout_records
                                                              : metrics.solid_records) += records;
        if (_translucent) metrics.translucent_calls += _batches.size();
        for (const auto& group : _batches) metrics.terrain_calls += group.Count != 0;
    }
    metrics.terrain_upload_bytes += _args.size_bytes() + _headers.size_bytes();
    for (const auto& extra : _extra) extra.Measure(metrics);
}

void ManagedTerrain::Upload(radray::RDGBuilder& graph) {
    if (_uploaded) return;
    _uploaded = true;
    _constants = FrameConstantBuffer(graph, std::as_bytes(std::span{&_params, 1}));
    _arguments = graph.CreateDynamicBuffer({.MaxSize = _args.size_bytes(), .Usage = radray::gpu::BufferUse::Indirect},
                                           radray::RDGUploadSource::BorrowedBytes(std::as_bytes(_args)));
    if (_depth) return;
    _instances = graph.CreateDynamicBuffer({.MaxSize = _headers.size_bytes(), .Usage = radray::gpu::BufferUse::Vertex},
                                           radray::RDGUploadSource::BorrowedBytes(std::as_bytes(_headers)));
    for (auto& batch : _batches) {
        batch.Data = ImportBuffer(*batch.Arena, graph);
        if (batch.IndexArena) batch.Indices = ImportBuffer(*batch.IndexArena, graph);
    }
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
    uint32_t view = 0;
    for (auto& pass : terrain._extra) {
        auto index = view++;
        if (pass._args.empty()) continue;
        const auto start = Clock::now();
        pass._instances = terrain._instances;
        pass.Upload(graph);
        for (size_t i = 0; i < pass._batches.size(); ++i) {
            pass._batches[i].Data = terrain._batches[i].Data;
        }
        if (!pass.Depth(graph, index)) return false;
        pass._planNs += Elapsed(start);
    }
    return true;
}

void ManagedTerrain::Import(radray::RDGBuilder&, FrameTextureImports& imports) {
    _atlas.Handle = imports.ImportSample(*_atlas.Texture);
    _light.Handle = imports.ImportSample(*_light.Texture);
    for (auto& image : _background)
        if (image.Texture) image.Handle = imports.ImportSample(*image.Texture);
}

template <class Builder>
void ManagedTerrain::Declare(Builder& pass) const {
    using radray::gpu::BufferSyncState;
    pass.ReadBuffer(_constants, BufferSyncState::CBuffer());
    pass.ReadBuffer(_instances, BufferSyncState::Vertex());
    pass.ReadBuffer(_arguments, BufferSyncState::Indirect());
    if (!_translucent) pass.ReadBuffer(_world->_indices, BufferSyncState::Index());
    for (size_t i = 0; i < _batches.size(); ++i) {
        const auto& batch = _batches[i];
        pass.ReadBuffer(batch.Data, BufferSyncState::ShaderRead());
        if (_translucent) pass.ReadBuffer(batch.Indices, BufferSyncState::Index());
    }
    if (!_depth) {
        pass.ReadTexture(_atlas.Handle);
        pass.ReadTexture(_light.Handle);
        for (const auto& image : _background)
            if (image.Texture) pass.ReadTexture(image.Handle);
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

void ManagedTerrain::SetTargetFormats(const RasterPassTargets& targets, radray::Rect area) noexcept {
    _targets = &targets;
    _area = area;
}

bool ManagedTerrain::IsCutout() const noexcept { return _cutout; }
bool ManagedTerrain::IsTranslucent() const noexcept { return _translucent; }
uint32_t ManagedTerrain::Layer() const noexcept { return _layer; }

bool ManagedTerrain::Prepare(radray::RDGPrepareContext& ctx, radray::gpu::TextureFormat depth) noexcept {
    return PrepareInto(ctx, *_targets, depth, _prepared, nullptr, {});
}

bool ManagedTerrain::PrepareWithTargets(radray::RDGPrepareContext& ctx, const RasterPassTargets& targets,
                                        radray::gpu::TextureFormat depth, const SrpMaterialPass* shaderOverride,
                                        std::span<const TerrainExtraBinding> extraBindings) noexcept {
    return PrepareInto(ctx, targets, depth, _prepared, shaderOverride, extraBindings);
}

bool ManagedTerrain::PrepareInto(radray::RDGPrepareContext& ctx, const RasterPassTargets& targets,
                                 radray::gpu::TextureFormat depth, PreparedTerrainDraw& out,
                                 const SrpMaterialPass* shaderOverride,
                                 std::span<const TerrainExtraBinding> extraBindings) const noexcept try {
    using radray::gpu::BindingKind;
    using radray::gpu::VertexFormat;
    using radray::gpu::VertexStepMode;
    out = {};
    auto& library = *_world->_shaders;
    const SrpMaterialPass* pass = shaderOverride;
    const char* name = "override";
    const bool depthOnly = _depth || targets.Formats.empty();
    if (!pass) {
        auto* builtin = library.Builtin("luciora:terrain");
        const bool hdr = targets.Formats.size() == 2;
        name = depthOnly ? "luciora:packed_depth" : _translucent ? (hdr ? "luciora:packed_translucent_hdr" : "luciora:packed_translucent")
                                                 : _cutout        ? (hdr ? "luciora:packed_cutout_hdr" : "luciora:packed_cutout")
                                                                  : (hdr ? "luciora:packed_hdr" : "luciora:packed");
        pass = builtin ? builtin->Find(name, 0) : nullptr;
    }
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
    if (!depthOnly) {
        for (auto format : targets.Formats) key.ColorTargets.push_back(radray::gpu::ColorTargetState::Default(format));
    }
    if (_translucent && !key.ColorTargets.empty()) {
        using radray::gpu::BlendFactor;
        using radray::gpu::BlendOperation;
        key.ColorTargets[0].Blend = radray::gpu::BlendState{
            {BlendFactor::SrcAlpha, BlendFactor::OneMinusSrcAlpha, BlendOperation::Add},
            {BlendFactor::One, BlendFactor::OneMinusSrcAlpha, BlendOperation::Add}};
    }
    key.DepthStencil = radray::gpu::DepthStencilState{.Format = depth, .DepthCompare = radray::gpu::CompareFunction::GreaterEqual};
    key.DepthStencil->DepthTestEnable = true;
    key.DepthStencil->DepthWriteEnable = true;
    constexpr uint32_t kSlot = 0;
    key.VertexLayouts.push_back({kSlot, sizeof(TerrainHeader), VertexStepMode::Instance});
    auto attr = [&](uint32_t binding, uint32_t offset, uint32_t location, VertexFormat format) {
        key.VertexAttributes.push_back({binding, offset, "TEXCOORD", location, format});
    };
    attr(kSlot, 0, 0, VertexFormat::SINT32X3);
    if (!depthOnly) attr(kSlot, 12, 1, VertexFormat::FLOAT32);
    attr(kSlot, 16, 2, VertexFormat::UINT32X2);
    out.Pso = library.Graphics(key, _depth ? nullptr : targets.Stage).Get();
    if (!out.Pso) {
        RADRAY_ERR_LOG("World PSO {} rejected, {} vertex attributes", name, key.VertexAttributes.size());
        return false;
    }
    out.InstanceView = {kSlot, FrameVertexView(ctx.ResolveBuffer(_instances))};
    if (!_translucent) out.IndexView = FrameIndexView(ctx.ResolveBuffer(_world->_indices));
    out.Indirect = ctx.ResolveBuffer(_arguments);

    const auto& asset = *pass->Shader;
    const auto* iface = asset.GetVariantInterface(0);
    if (!iface) return false;
    const auto findExtra = [&](std::string_view bindingName) -> const TerrainExtraBinding* {
        for (const auto& extra : extraBindings) {
            if (extra.Name == bindingName) return &extra;
        }
        return nullptr;
    };
    auto bindImageView = [&](std::pmr::vector<radray::TransientParameterBinding>& group, uint32_t bindingId, const Image& input, bool asSampler) {
        if (!input.Texture) return false;
        const auto& b = input.Binding;
        if (asSampler) {
            auto* state = GetTextureSampler(ctx.GetSlot().GetDevice(), b.Format & 63u, b.Sampling);
            if (!state) return false;
            group.push_back({bindingId, 0, state});
        } else {
            auto* view = GetSamplingView(ctx, *input.Texture, input.Handle, b.Sampling);
            if (!view) return false;
            group.push_back({bindingId, 0, view});
        }
        return true;
    };

    uint32_t heapGroup = UINT32_MAX;
    uint32_t heapSlot = UINT32_MAX;
    FrameParameterBindings groups(ctx.GetSlot());
    for (const auto& descGroup : asset.GetLayoutDesc().Groups) {
        const uint32_t groupSlot = descGroup.GroupSlot;
        if (groupSlot >= out.ViewSets.size()) return false;
        auto& bindingsOut = groups.Group(groupSlot);
        for (const auto& entry : descGroup.Bindings) {
            const RhiBindingRef ref{groupSlot, entry.Binding.BindingId};
            if (std::ranges::find(iface->ActiveBindings, ref) == iface->ActiveBindings.end()) continue;
            const std::string_view bindingName{entry.Name.data(), entry.Name.size()};
            const auto kind = entry.Binding.Kind;
            const uint32_t id = entry.Binding.BindingId;

            if (bindingName == "Heap") {
                if (kind != BindingKind::RawBuffer || heapGroup != UINT32_MAX) return false;
                heapGroup = groupSlot;
                heapSlot = id;
                continue;
            }
            if (const auto* extra = findExtra(bindingName)) {
                if (extra->Sampler) {
                    if (kind != BindingKind::Sampler) return false;
                    bindingsOut.push_back({id, 0, extra->Sampler});
                } else if (extra->Buffer.IsValid()) {
                    auto slice = ctx.ResolveBuffer(extra->Buffer);
                    if (!slice.Buffer || slice.Size < entry.BufferByteSize) return false;
                    if (kind == BindingKind::CBuffer) {
                        bindingsOut.push_back(FrameConstantBinding(id, slice));
                    } else if (kind == BindingKind::TypedBuffer || kind == BindingKind::RWTypedBuffer) {
                        bindingsOut.push_back({id, 0, radray::gpu::ShaderTexelBufferBinding{slice.Buffer.Get(), {slice.Offset, slice.Size}, extra->View.Format}});
                    } else if (kind == BindingKind::RawBuffer || kind == BindingKind::RWRawBuffer || kind == BindingKind::RWStructuredBuffer) {
                        bindingsOut.push_back({id, 0, radray::gpu::ShaderBufferBinding{slice.Buffer.Get(), {slice.Offset, slice.Size}, extra->Stride}});
                    } else {
                        return false;
                    }
                } else if (extra->Texture.IsValid()) {
                    if (kind != BindingKind::Texture && kind != BindingKind::RWTexture) return false;
                    auto viewDesc = extra->View;
                    if (kind == BindingKind::RWTexture) viewDesc.Usage = radray::gpu::TextureViewUsage::UnorderedAccess;
                    auto view = ctx.ResolveView(extra->Texture, viewDesc);
                    if (!view) return false;
                    bindingsOut.push_back({id, 0, view.Get()});
                } else {
                    return false;
                }
                continue;
            }
            if (bindingName == "View" && kind == BindingKind::CBuffer) {
                bindingsOut.push_back(FrameConstantBinding(id, ctx.ResolveBuffer(_constants)));
            } else if (bindingName == "Atlas" && kind == BindingKind::Texture) {
                if (!bindImageView(bindingsOut, id, _atlas, false)) return false;
            } else if (bindingName == "AtlasSampler" && kind == BindingKind::Sampler) {
                if (!bindImageView(bindingsOut, id, _atlas, true)) return false;
            } else if (bindingName == "Lightmap" && kind == BindingKind::Texture) {
                if (!bindImageView(bindingsOut, id, _light, false)) return false;
            } else if (bindingName == "LightSampler" && kind == BindingKind::Sampler) {
                if (!bindImageView(bindingsOut, id, _light, true)) return false;
            } else if (bindingName == "Sky" && kind == BindingKind::Texture) {
                if (!bindImageView(bindingsOut, id, _background[0].Texture ? _background[0] : _atlas, false)) return false;
            } else if (bindingName == "Clouds" && kind == BindingKind::Texture) {
                if (!bindImageView(bindingsOut, id, _background[1].Texture ? _background[1] : _atlas, false)) return false;
            } else if (bindingName == "CloudsDepth" && kind == BindingKind::Texture) {
                if (!bindImageView(bindingsOut, id, _background[2].Texture ? _background[2] : _atlas, false)) return false;
            } else if (bindingName == "WaterMask" && kind == BindingKind::Texture) {
                if (!bindImageView(bindingsOut, id, _background[3].Texture ? _background[3] : _atlas, false)) return false;
            } else {
                RADRAY_ERR_LOG("ManagedTerrain: unsatisfied active binding '{}' for shader {}", bindingName, name);
                return false;
            }
        }
    }

    for (uint32_t g = 0; g < out.ViewSets.size(); ++g) {
        if (g == heapGroup) continue;
        auto& group = groups.Group(g);
        if (group.empty()) continue;
        auto groupLayout = layout->GetGroupLayout(g).Release();
        if (!groupLayout) return false;
        EnsureOrderedBindings(group);
        out.ViewSets[g] = ctx.GetSlot().AcquireParameterSet(groupLayout, group).Get();
        if (!out.ViewSets[g]) return false;
    }

    out.HeapGroup = heapGroup;
    auto& memory = ctx.GetSlot().GetMemoryResource();
    if (heapGroup != UINT32_MAX) {
        auto heapLayout = layout->GetGroupLayout(heapGroup).Release();
        if (!heapLayout) return false;
        out.BatchSets = FrameArray<radray::gpu::ShaderParameterSet*>(memory, _batches.size());
        const auto& baseHeapBindings = groups.Group(heapGroup);
        std::pmr::vector<radray::TransientParameterBinding> batchBindings(&memory);
        for (size_t i = 0; i < _batches.size(); ++i) {
            auto slice = ctx.ResolveBuffer(_batches[i].Data);
            batchBindings.assign(baseHeapBindings.begin(), baseHeapBindings.end());
            batchBindings.push_back({heapSlot, 0, radray::gpu::ShaderBufferBinding{slice.Buffer.Get(), {slice.Offset, slice.Size & ~uint64_t(3)}, 0}});
            EnsureOrderedBindings(batchBindings);
            out.BatchSets[i] = ctx.GetSlot().AcquireParameterSet(heapLayout, batchBindings).Get();
            if (!out.BatchSets[i]) return false;
        }
    }
    if (_translucent) {
        out.BatchIndices = FrameArray<radray::gpu::IndexBufferView>(memory, _batches.size());
        for (size_t i = 0; i < _batches.size(); ++i) {
            const auto index = ctx.ResolveBuffer(_batches[i].Indices);
            if (index.Offset > UINT32_MAX) return false;
            out.BatchIndices[i] = {index.Buffer.Get(), uint32_t(index.Offset), _batches[i].IndexStride};
        }
    }
    return true;
} catch (...) {
    AbortUnexpectedException("ManagedTerrain::PrepareInto");
}

bool ManagedTerrain::RecordWithPass(radray::gpu::GraphicsCommandEncoder& enc, const SrpMaterialPass* shaderOverride) const noexcept {
    (void)shaderOverride;
    return RecordPrepared(enc, _prepared);
}

bool ManagedTerrain::Record(radray::gpu::GraphicsCommandEncoder& enc) const noexcept {
    return RecordPrepared(enc, _prepared);
}

bool ManagedTerrain::RecordPrepared(radray::gpu::GraphicsCommandEncoder& enc, const PreparedTerrainDraw& prepared) const noexcept {
    const auto start = Clock::now();
    enc.BindGraphicsPipelineState(prepared.Pso);
    for (uint32_t g = 0; g < prepared.ViewSets.size(); ++g) {
        if (g != prepared.HeapGroup && prepared.ViewSets[g]) {
            enc.BindShaderParameterSet(g, prepared.ViewSets[g]);
        }
    }
    if (!_translucent) enc.BindIndexBuffer(prepared.IndexView);
    enc.BindVertexBuffers({&prepared.InstanceView, 1});
    radray::gpu::ShaderParameterSet* boundSet = nullptr;
    for (size_t i = 0; i < _batches.size(); ++i) {
        const auto& batch = _batches[i];
        if (!batch.Count) continue;
        if (prepared.HeapGroup != UINT32_MAX && boundSet != prepared.BatchSets[i]) {
            boundSet = prepared.BatchSets[i];
            enc.BindShaderParameterSet(prepared.HeapGroup, boundSet);
        }
        if (_translucent) enc.BindIndexBuffer(prepared.BatchIndices[i]);
        enc.DrawIndexedIndirect(prepared.Indirect.Buffer.Get(), prepared.Indirect.Offset + uint64_t(batch.First) * sizeof(TerrainArgument), batch.Count);
    }
    _recordNs = Elapsed(start);
    return enc.IsValid();
}
}  // namespace luciora
