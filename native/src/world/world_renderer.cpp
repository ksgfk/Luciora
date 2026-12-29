#include "world/world_renderer.h"

#include "abi/exception.h"
#include "core/quad_indices.h"
#include "graph/frame_plan.h"
#include "graph/frame_upload.h"
#include "pipeline/luisa_pass.h"
#include "pipeline/raster_records.h"
#include "program/luisa_program.h"
#include "program/rhi_pipeline_library.h"

#include <radray/logger.h>
#include <radray/profiler.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>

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

uint32_t EncodeAtlasFilterMode(const wire::Binding& binding) noexcept {
    const uint32_t bits = binding.Format & 63u;
    const bool noMip = (bits & 32u) != 0u || !std::isfinite(binding.Sampling.max_lod) || binding.Sampling.max_lod < 0.5f;
    const bool linear = ((bits & 4u) != 0u) || ((bits & 8u) != 0u);
    if (!noMip && binding.Sampling.max_anisotropy > 1u) return 3u;
    if (!noMip && linear && (bits & 16u) != 0u) return 2u;
    if (linear) return 1u;
    return 0u;
}

compiler::LuisaRasterShaderDesc<shaders::TerrainForwardSignature> SelectTerrainForwardDesc(
    bool slim,
    bool translucent,
    bool cutout,
    bool hdr,
    uint32_t filterMode) noexcept {
    if (slim) {
        if (translucent) {
            return hdr ? shaders::TerrainSlimTranslucentHdrShaderDesc(filterMode)
                       : shaders::TerrainSlimTranslucentShaderDesc(filterMode);
        }
        if (cutout) {
            return hdr ? shaders::TerrainSlimCutoutHdrShaderDesc(filterMode)
                       : shaders::TerrainSlimCutoutShaderDesc(filterMode);
        }
        return hdr ? shaders::TerrainSlimSolidHdrShaderDesc(filterMode)
                   : shaders::TerrainSlimSolidShaderDesc(filterMode);
    }
    if (translucent) {
        return hdr ? shaders::TerrainTranslucentHdrShaderDesc(filterMode)
                   : shaders::TerrainTranslucentShaderDesc(filterMode);
    }
    if (cutout) {
        return hdr ? shaders::TerrainCutoutHdrShaderDesc(filterMode)
                   : shaders::TerrainCutoutShaderDesc(filterMode);
    }
    return hdr ? shaders::TerrainSolidHdrShaderDesc(filterMode)
               : shaders::TerrainSolidShaderDesc(filterMode);
}

compiler::LuisaRasterShaderDesc<shaders::TerrainBindlessForwardSignature> SelectTerrainBindlessForwardDesc(
    bool slim,
    bool translucent,
    bool cutout,
    bool hdr,
    uint32_t filterMode) noexcept {
    if (slim) {
        if (translucent) {
            return hdr ? shaders::TerrainSlimBindlessTranslucentHdrShaderDesc(filterMode)
                       : shaders::TerrainSlimBindlessTranslucentShaderDesc(filterMode);
        }
        if (cutout) {
            return hdr ? shaders::TerrainSlimBindlessCutoutHdrShaderDesc(filterMode)
                       : shaders::TerrainSlimBindlessCutoutShaderDesc(filterMode);
        }
        return hdr ? shaders::TerrainSlimBindlessSolidHdrShaderDesc(filterMode)
                   : shaders::TerrainSlimBindlessSolidShaderDesc(filterMode);
    }
    if (translucent) {
        return hdr ? shaders::TerrainBindlessTranslucentHdrShaderDesc(filterMode)
                   : shaders::TerrainBindlessTranslucentShaderDesc(filterMode);
    }
    if (cutout) {
        return hdr ? shaders::TerrainBindlessCutoutHdrShaderDesc(filterMode)
                   : shaders::TerrainBindlessCutoutShaderDesc(filterMode);
    }
    return hdr ? shaders::TerrainBindlessSolidHdrShaderDesc(filterMode)
               : shaders::TerrainBindlessSolidShaderDesc(filterMode);
}

luciora_gpu_texture_sampling ClampedAtlasSampling(const ManagedTerrain::Image& image) noexcept {
    auto sampling = image.Binding.Sampling;
    const uint32_t bits = image.Binding.Format & 63u;
    if (!image.Texture) return sampling;
    constexpr uint32_t kMaxReasonableMips = 64u;
    const uint32_t totalMips = std::min(image.Texture->Desc.MipLevels, kMaxReasonableMips);
    if (totalMips == 0u || sampling.base_mip >= totalMips) return sampling;
    const uint32_t avail = totalMips - sampling.base_mip;
    uint32_t mips = sampling.mip_count ? std::min(sampling.mip_count, avail) : avail;
    if ((bits & 32u) != 0u || !std::isfinite(sampling.max_lod) || sampling.max_lod < 0.5f) {
        mips = 1u;
    } else {
        const float maxLevelsF = std::floor(sampling.max_lod) + 1.0f;
        if (maxLevelsF < static_cast<float>(mips)) {
            mips = std::max(1u, static_cast<uint32_t>(maxLevelsF));
        }
    }
    sampling.mip_count = std::max(1u, mips);
    return sampling;
}

bool EmitTitanClustersForLayer(
    const VisibleLayer& item,
    uint32_t pageSlot,
    float visibility,
    bool cutout,
    bool extendedColor,
    std::span<shaders::TitanClusterInstanceData> outClusters,
    std::span<TerrainArgument> outArgs,
    uint32_t& count) noexcept {
    const auto& desc = *item.Layer;
    uint32_t totalLayerClusters = 0u;
    for (uint32_t b = 0u; b < LUCIORA_BUCKET_COUNT; ++b) {
        totalLayerClusters += (desc.buckets[b].quad_count + 63u) / 64u;
    }
    const uint64_t endTexel = (desc.byte_offset + desc.byte_size) / 16u;
    if (endTexel < totalLayerClusters || endTexel > UINT32_MAX) return false;
    const uint32_t clusterTableBaseTexel = static_cast<uint32_t>(endTexel - totalLayerClusters);

    uint32_t clusterIdxInLayer = 0u;
    for (uint32_t b = 0u; b < LUCIORA_BUCKET_COUNT; ++b) {
        const auto range = desc.buckets[b];
        const uint32_t bucketClusters = (range.quad_count + 63u) / 64u;
        if (!(item.Mask & (1u << b))) {
            clusterIdxInLayer += bucketClusters;
            continue;
        }
        uint32_t offset = 0u;
        while (offset < range.quad_count) {
            if (count >= outClusters.size()) return false;
            const uint32_t qCount = std::min(64u, range.quad_count - offset);
            const uint32_t startQuad = range.start_quad + offset;
            if (!outArgs.empty()) {
                if (count >= outArgs.size()) return false;
                outArgs[count] = {qCount * 6u, 1u, 0u, 0u, count};
            }
            auto& cl = outClusters[count];
            cl = {};
            std::copy_n(item.Section->origin, 3, cl.Origin);
            cl.ClusterIdPlusOne = count + 1u;
            cl.HotTexelOffset = desc.face_texel_offset + startQuad * 2u;
            cl.ColdTexelOffset = desc.face_texel_offset + desc.face_count * 2u + startQuad;
            cl.DictTexelOffset = desc.baked_texel_offset;
            cl.PageSlot = pageSlot;
            cl.Visibility = visibility;
            cl.Flags = (qCount & 0xFFFFu) |
                       (cutout ? (1u << 16u) : 0u) |
                       (extendedColor ? (1u << 17u) : 0u) |
                       ((b & 0x3Fu) << 24u);
            cl.ClusterTexelOffset = clusterTableBaseTexel + clusterIdxInLayer;
            ++clusterIdxInLayer;
            ++count;
            offset += qCount;
        }
    }
    return true;
}
}  // namespace

bool WorldFrameContext::Resolve(luciora_gpu_renderer* owner) {
    using radray::gpu::TextureFormat;
    auto valid = [owner](luciora_gpu_texture* value) {
        return ResolveHandle(owner, value) && value->Desc.ArrayLayers == 1 && (value->Desc.Usage & radray::gpu::TextureUse::Resource);
    };
    const bool mainDepthValid =
        !MainDepth ||
        (ResolveHandle(owner, MainDepth) && (MainDepth->Flags & LUCIORA_GPU_TEXTURE_ATTACHMENT) != 0u &&
         radray::gpu::IsDepthStencilFormat(MainDepth->Desc.Format));
    const bool materialsValid =
        (!Materials && MaterialCount == 0u) ||
        (ResolveHandle(owner, Materials) && Materials->Gpu &&
         (Materials->Usage & LUCIORA_GPU_BUFFER_TEXEL) && MaterialCount &&
         MaterialCount <= UINT16_MAX && Materials->Size == uint64_t(MaterialCount) * 64);
    if (!valid(Block) || !valid(Lightmap) || !mainDepthValid || !materialsValid || Reserved || (Capabilities & ~4095u) ||
        (AtlasSamplerFormat & ~63u) || (TerrainFlags & ~1u) ||
        AtlasSampling.base_mip >= Block->Desc.MipLevels || !AtlasSampling.mip_count ||
        AtlasSampling.mip_count > Block->Desc.MipLevels - AtlasSampling.base_mip ||
        !std::isfinite(AtlasSampling.max_lod) || !AtlasSampling.max_anisotropy ||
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
const TerrainLayerAtlasState& WorldRenderer::LayerAtlasState(uint32_t layer) const noexcept {
    return _layerAtlasState[layer < LUCIORA_LAYER_COUNT ? layer : 0u];
}
const luciora_world_view_desc& WorldRenderer::View() const noexcept { return _view; }
const luciora_environment_desc& WorldRenderer::Environment() const noexcept { return _environment; }
bool WorldRenderer::HasEnvironment() const noexcept { return _hasEnvironment; }
std::span<const VisibleLayer> WorldRenderer::Layers() const noexcept { return _layers; }
const VisibleScene* WorldRenderer::RawScene() const noexcept { return _scene; }
uint32_t WorldRenderer::DepthViews() const noexcept { return _views; }
bool WorldRenderer::Ordered() const noexcept { return _ordered; }

bool WorldRenderer::Complete() const noexcept {
    return !_ordered || (_drawn & (1u << LUCIORA_TRANSLUCENT)) ||
           std::ranges::none_of(_layers, [](const VisibleLayer& item) { return item.Layer->layer == LUCIORA_TRANSLUCENT; });
}

void WorldRenderer::RequireQuads(uint32_t count) noexcept { _maxQuads = std::max(_maxQuads, count); }
radray::RDGBufferHandle WorldRenderer::Indices() const noexcept { return _indices; }
bool WorldRenderer::BindlessEnabled() const noexcept { return _bindless; }
bool WorldRenderer::RgssEnabled() const noexcept { return _rgss; }
bool WorldRenderer::WireframeEnabled() const noexcept { return _wireframe; }
radray::RDGBufferHandle WorldRenderer::BindlessSlotTable() const noexcept { return _bindlessSlotTable; }
radray::RDGBufferHandle WorldRenderer::BindlessBufferMeta() const noexcept { return _bindlessBufferMeta; }
uint32_t WorldRenderer::TerrainPageCount() const noexcept { return _terrainPageCount; }
std::span<luciora_gpu_buffer* const> WorldRenderer::TerrainPageBuffers() const noexcept {
    return _terrainPages.first(_terrainPageCount);
}
std::span<const radray::RDGBufferHandle> WorldRenderer::TerrainPageHandles() const noexcept {
    return _terrainPageHandles.first(_terrainPageCount);
}
bool WorldRenderer::IsSectionFullyVisible(const luciora_terrain_section_desc& section) const noexcept {
    return VisibleScene::Visibility(section.fade_start_ms, _now, _fade) >= 1.0f;
}
LuisaBindlessInput WorldRenderer::TerrainBindlessInput() const noexcept {
    return LuisaBindlessInput{
        .SlotTable = _bindlessSlotTable,
        .BufferMetadata = _bindlessBufferMeta,
        .SlotCount = _terrainPageCount,
        .Buffers = TerrainPageHandles(),
        .PrepareBufferHeapSet = +[](void* userData,
                                    radray::RDGPrepareContext& ctx,
                                    radray::gpu::BindingGroupLayout* layout) noexcept {
            return static_cast<const WorldRenderer*>(userData)->PrepareBindlessHeap(ctx, layout);
        },
        .PrepareBufferHeapUserData = const_cast<WorldRenderer*>(this)};
}

bool WorldRenderer::Capture(std::pmr::memory_resource& memory, std::span<const radray::byte> bytes, VisibleScene& scene, luciora_gpu_renderer* owner, LuisaShaderRuntime& luisa) {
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
        (envelope.Options & 255) > 4 || (envelope.Options & ~2047u)) return false;
    _views = envelope.Options & 255;
    _now = envelope.Now;
    _fade = envelope.Fade;
    _rgss = (envelope.Options & 256u) != 0;
    _ordered = (envelope.Options & 512u) != 0;
    _wireframe = (envelope.Options & 1024u) != 0;
    _luisa = &luisa;
    _scene = nullptr;
    _layers = {};
    _bindless = luisa.Caps().DescriptorIndexing;
    _bindlessUploaded = false;
    _residentPagesRegistered = false;
    _bindlessHeapCache = {};
    _bindlessHeapCacheCount = 0u;
    _bindlessSlotTable = {};
    _bindlessBufferMeta = {};
    _terrainPageCount = 0u;
    _terrainPageSlots = {};
    _terrainPages = {};
    _terrainPageHandles = {};
    _hasEnvironment = false;
    _environment = {};
    _layerAtlasState = {};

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
                if (hasCore || payload.size() != 368) return false;
                std::memcpy(&_view, payload.data(), sizeof(_view));
                std::memcpy(&_context, payload.data() + 264, sizeof(_context));
                if (!_context.Resolve(owner)) {
                    RADRAY_ERR_LOG("Invalid world atlas, material table or takeover descriptor");
                    return false;
                }
                if (_ordered && _context.Takeover != LUCIORA_TAKEOVER_L3_EXCLUSIVE_RESIDENT) return false;
                _layerAtlasState.fill({_context.Block,
                                       _context.AtlasSampling,
                                       _context.AtlasSamplerFormat & 63u,
                                       (_context.TerrainFlags & 1u) != 0u});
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
                _terrainPageSlots = FrameArray<uint32_t>(memory, resources.size());
                _terrainPages = FrameArray<luciora_gpu_buffer*>(memory, resources.size());
                _terrainPageHandles = FrameArray<radray::RDGBufferHandle>(memory, resources.size());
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
    const bool resident360 = (_context.Capabilities & LUCIORA_CAP_RESIDENT_360_SCENE) != 0u;
    const TerrainResourceValidator validator{
        this,
        &WorldRenderer::ValidateResourceSlice,
        &WorldRenderer::ValidateResourceLive,
        resident360,
        (_bindless && resident360) ? LuisaShaderRuntime::kMaxBindlessDescriptors : UINT32_MAX};
    if (!scene.Apply(envelope.Epoch, _view, removed, updates, visible, &validator)) {
        RADRAY_ERR_LOG("Invalid world delta ({} sections, {} visible, {} removed)", updates.size(), visible.size(), removed.size());
        return false;
    }
    _scene = &scene;
    _layers = scene.Layers();
    if (_bindless && HasResident360() && !RegisterResident360Pages()) {
        return false;
    }
    return true;
}

bool WorldRenderer::HasResident360() const noexcept {
    return _scene != nullptr && (_context.Capabilities & LUCIORA_CAP_RESIDENT_360_SCENE) != 0u;
}

bool WorldRenderer::PackResidentClusters(
    std::pmr::memory_resource& scratch,
    std::span<const VisibleLayer> sourceLayers,
    bool extendedColor,
    std::pmr::vector<shaders::TitanClusterInstanceData>& outClusters) {
    if (sourceLayers.empty()) return true;

    struct Entry {
        const VisibleLayer* Item;
        uint32_t ArenaId;
        uint32_t PageSlot;
    };
    std::pmr::vector<Entry> entries(&scratch);
    entries.reserve(sourceLayers.size());
    std::pmr::vector<uint8_t> seenNewPages(&scratch);
    if (_bindless) {
        seenNewPages.assign(_terrainPageSlots.size(), 0u);
    }
    size_t totalClusters = 0u;
    uint32_t pendingNewPages = 0u;
    for (const auto& item : sourceLayers) {
        if (!item.Section || !item.Layer) return false;
        const auto& desc = *item.Layer;
        if (desc.layer == LUCIORA_TRANSLUCENT || desc.format != LUCIORA_TERRAIN_TITAN_CLUSTER_SOA) {
            return false;
        }
        size_t layerClusters = 0u;
        uint32_t totalLayerClusters = 0u;
        for (uint32_t b = 0u; b < LUCIORA_BUCKET_COUNT; ++b) {
            const uint32_t qCount = desc.buckets[b].quad_count;
            const uint32_t bClusters = (qCount + 63u) / 64u;
            totalLayerClusters += bClusters;
            if ((item.Mask & (1u << b)) && qCount) layerClusters += bClusters;
        }
        if (!layerClusters) continue;

        const auto arenaId = ResourceIndex(desc.heap_resource_id);
        auto* arena = arenaId ? _resources[arenaId - 1].Buffer : nullptr;
        if (!arena || !(arena->Usage & LUCIORA_GPU_BUFFER_TEXEL) ||
            !BufferContainsRange(*arena, desc.byte_offset, desc.byte_size)) {
            return false;
        }
        const uint64_t endTexel = (desc.byte_offset + desc.byte_size) / 16u;
        if (endTexel < totalLayerClusters || endTexel > UINT32_MAX) return false;

        if (_bindless && !_terrainPageSlots[arenaId - 1]) {
            if (_bindlessUploaded) {
                RADRAY_ERR_LOG("Cannot register new terrain page after UploadBindless");
                return false;
            }
            if (!seenNewPages[arenaId - 1]) {
                seenNewPages[arenaId - 1] = 1u;
                ++pendingNewPages;
            }
        }
        entries.push_back({&item, arenaId, 0u});
        totalClusters += layerClusters;
    }
    if (!totalClusters) return true;
    if (_bindless && uint64_t(_terrainPageCount) + pendingNewPages > LuisaShaderRuntime::kMaxBindlessDescriptors) {
        return false;
    }
    const size_t baseCount = outClusters.size();
    if (uint64_t(baseCount) + uint64_t(totalClusters) > UINT32_MAX) {
        return false;
    }

    // All inputs, bounds, and bindless page slots are validated; commit without partial state.
    for (auto& entry : entries) {
        if (_bindless) {
            entry.PageSlot = RegisterTerrainPage(entry.ArenaId);
            if (entry.PageSlot == UINT32_MAX) return false;
        }
    }
    outClusters.resize(baseCount + totalClusters);
    uint32_t count = static_cast<uint32_t>(baseCount);
    const std::span<shaders::TitanClusterInstanceData> outSpan{outClusters};
    for (const auto& entry : entries) {
        const auto& item = *entry.Item;
        const bool cutout = item.Layer->layer == LUCIORA_CUTOUT;
        const float vis = VisibleScene::Visibility(item.Section->fade_start_ms, _now, _fade);
        if (!EmitTitanClustersForLayer(item, entry.PageSlot, vis, cutout, extendedColor, outSpan, {}, count)) {
            outClusters.resize(baseCount);
            return false;
        }
    }
    outClusters.resize(count);
    return true;
}

bool WorldRenderer::ValidateResourceSlice(void* userData, luciora_resource_id id, uint64_t offset, uint64_t size, bool indexBuffer) noexcept {
    const auto* self = static_cast<const WorldRenderer*>(userData);
    const auto idx = self->ResourceIndex(id);
    if (!idx) return false;
    const auto* buffer = self->_resources[idx - 1].Buffer;
    const uint32_t requiredUsage = indexBuffer ? LUCIORA_GPU_BUFFER_INDEX : LUCIORA_GPU_BUFFER_TEXEL;
    return buffer != nullptr && (buffer->Usage & requiredUsage) != 0u && BufferContainsRange(*buffer, offset, size);
}

bool WorldRenderer::ValidateResourceLive(void* userData, luciora_resource_id id, bool indexBuffer) noexcept {
    const auto* self = static_cast<const WorldRenderer*>(userData);
    const auto idx = self->ResourceIndex(id);
    if (!idx) return false;
    const auto* buffer = self->_resources[idx - 1].Buffer;
    const uint32_t requiredUsage = indexBuffer ? LUCIORA_GPU_BUFFER_INDEX : LUCIORA_GPU_BUFFER_TEXEL;
    return buffer != nullptr && (buffer->Usage & requiredUsage) != 0u;
}

uint32_t WorldRenderer::ResourceIndex(uint64_t id) const noexcept {
    if (_resourceSlots.empty()) return 0u;
    const size_t mask = _resourceSlots.size() - 1;
    size_t slot = id & mask;
    while (const auto value = _resourceSlots[slot]) {
        if (_resources[value - 1].Id == id) return value;
        slot = (slot + 1) & mask;
    }
    return 0;
}

uint32_t WorldRenderer::RegisterTerrainPage(uint32_t resourceIndex) noexcept {
    if (!resourceIndex || resourceIndex > _terrainPageSlots.size()) return UINT32_MAX;
    auto& slot = _terrainPageSlots[resourceIndex - 1];
    if (!slot) {
        if (_bindlessUploaded) {
            RADRAY_ERR_LOG("Cannot register new terrain page after UploadBindless");
            return UINT32_MAX;
        }
        if (_terrainPageCount >= LuisaShaderRuntime::kMaxBindlessDescriptors) return UINT32_MAX;
        _terrainPages[_terrainPageCount] = _resources[resourceIndex - 1].Buffer;
        slot = ++_terrainPageCount;
    }
    return slot - 1u;
}

bool WorldRenderer::RegisterResident360Pages() noexcept {
    if (_residentPagesRegistered) return true;
    if (!_scene || !HasResident360()) return true;
    for (const auto heapId : _scene->TitanResidentClusterHeaps()) {
        const auto arenaId = ResourceIndex(heapId);
        if (!arenaId) return false;
        const auto* arena = _resources[arenaId - 1].Buffer;
        if (!arena || !(arena->Usage & LUCIORA_GPU_BUFFER_TEXEL)) return false;
        if (RegisterTerrainPage(arenaId) == UINT32_MAX) return false;
    }
    _residentPagesRegistered = true;
    return true;
}

bool WorldRenderer::UploadBindless(radray::RDGBuilder& graph) {
    if (!_bindless || _bindlessUploaded) return true;
    if (!RegisterResident360Pages()) return false;
    if (!_terrainPageCount) return true;
    _bindlessUploaded = true;
    for (uint32_t i = 0; i < _terrainPageCount; ++i) {
        _terrainPageHandles[i] = ImportBuffer(*_terrainPages[i], graph);
    }
    const uint64_t slotBytes = uint64_t{_terrainPageCount} * 3u * sizeof(uint32_t);
    _bindlessSlotTable = graph.CreateDynamicBuffer(
        {
            .MaxSize = slotBytes,
            .Usage = radray::gpu::BufferUse::Resource,
            .Alignment = 16u,
            .Residency = radray::DynamicBufferResidency::HostOnly,
        },
        radray::RDGUploadSource::Generated(
            slotBytes,
            _terrainPageCount,
            +[](const uint32_t& count, radray::RDGUploadWriteContext& ctx) noexcept {
                auto* words = reinterpret_cast<uint32_t*>(ctx.Bytes.data());
                for (uint32_t i = 0; i < count; ++i) {
                    words[i * 3u + 0u] = i;
                    words[i * 3u + 1u] = 0u;
                    words[i * 3u + 2u] = 0u;
                }
                return true;
            }));
    if (!_luisa->TargetConfig().D3D12) {
        const uint64_t metaBytes = uint64_t{_terrainPageCount} * sizeof(compiler::LuisaSpirvBufferMetadata);
        const std::span<luciora_gpu_buffer* const> pages = _terrainPages.first(_terrainPageCount);
        _bindlessBufferMeta = graph.CreateDynamicBuffer(
            {
                .MaxSize = metaBytes,
                .Usage = radray::gpu::BufferUse::Resource,
                .Alignment = 16u,
                .Residency = radray::DynamicBufferResidency::HostOnly,
            },
            radray::RDGUploadSource::Generated(
                metaBytes,
                pages,
                +[](const std::span<luciora_gpu_buffer* const>& list, radray::RDGUploadWriteContext& ctx) noexcept {
                    auto* meta = reinterpret_cast<compiler::LuisaSpirvBufferMetadata*>(ctx.Bytes.data());
                    for (size_t i = 0; i < list.size(); ++i) {
                        meta[i] = {0u, list[i]->Size, 0u, static_cast<uint64_t>(i)};
                    }
                    return true;
                }));
    }
    return true;
}

radray::gpu::ShaderParameterSet* WorldRenderer::PrepareBindlessHeap(
    radray::RDGPrepareContext& ctx,
    radray::gpu::BindingGroupLayout* layout) const noexcept try {
    if (!layout || !_terrainPageCount) return nullptr;
    for (uint32_t i = 0u; i < _bindlessHeapCacheCount; ++i) {
        if (_bindlessHeapCache[i].Layout == layout) return _bindlessHeapCache[i].Set;
    }
    auto* set = _luisa->AcquireBindlessSet(ctx.GetSlot(), layout, _terrainPageCount);
    if (!set) return nullptr;
    for (uint32_t i = 0; i < _terrainPageCount; ++i) {
        const auto resolved = ctx.ResolveBuffer(_terrainPageHandles[i]);
        if (!resolved.Buffer ||
            !set->Set(0u, i, radray::gpu::ShaderBufferBinding{resolved.Buffer.Get(), {resolved.Offset, resolved.Size}, 0u})) {
            RADRAY_ERR_LOG("Failed writing bindless terrain page slot {}", i);
            return nullptr;
        }
    }
    if (!set->FlushWrites()) {
        RADRAY_ERR_LOG("Failed flushing bindless terrain page parameter set");
        return nullptr;
    }
    const uint32_t cacheSlot = (_bindlessHeapCacheCount < _bindlessHeapCache.size())
                                   ? _bindlessHeapCacheCount++
                                   : 0u;
    _bindlessHeapCache[cacheSlot] = {layout, set};
    return set;
} catch (...) {
    AbortUnexpectedException("WorldRenderer::PrepareBindlessHeap");
}

bool WorldRenderer::Terrain(std::pmr::memory_resource& memory, const WorldDraw& mark, std::span<const radray::byte> bytes, luciora_gpu_renderer* owner, const RasterPassTargets& targets, radray::Rect area, ManagedTerrain*& result) {
    const auto layer = (mark.Layer & 3u) - 1;
    if (layer >= LUCIORA_LAYER_COUNT) return false;
    if (layer == LUCIORA_TRANSLUCENT && (!_ordered || targets.Stage)) return false;
    wire::Draw draw{};
    if (!wire::ReadRasterHeader(bytes, draw) || (draw.Kind != 3 && draw.Kind != 1) || !draw.Count) return false;
    const auto& scissor = draw.Scissor;
    if (!scissor.Width || !scissor.Height || scissor.X < area.X || scissor.Y < area.Y ||
        uint64_t(scissor.X) + scissor.Width > uint64_t(area.X) + area.Width ||
        uint64_t(scissor.Y) + scissor.Height > uint64_t(area.Y) + area.Height) {
        return false;
    }
    const bool firstForLayer = (_drawn & (1u << layer)) == 0u;
    auto& pass = FrameArray<ManagedTerrain>(memory, 1).front();
    pass._vertexParams.ExtendedColor = (mark.Layer & 4u) != 0;
    pass._area = area;
    pass._scissor = scissor;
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
        pass._pixelParams.Features |= 1u << j;
    }
    if ((mark.Clouds == UINT32_MAX) != (mark.CloudsDepth == UINT32_MAX) ||
        (mark.Clouds != UINT32_MAX && mark.Sky == UINT32_MAX)) return false;
    _drawn |= 1u << layer;
    if (firstForLayer) {
        _layerAtlasState[layer] = {
            pass._atlas.Texture,
            pass._atlas.Binding.Sampling,
            uint32_t(pass._atlas.Binding.Format & 63u),
            pass._vertexParams.ExtendedColor != 0u};
    }
    if (!pass.Create(memory, *this, layer)) return false;
    const bool attachExtra = firstForLayer && layer != LUCIORA_TRANSLUCENT && _views;
    if (pass._args.empty() && !(attachExtra && HasResident360())) return layer != LUCIORA_TRANSLUCENT;
    if (attachExtra) {
        pass._extra = FrameArray<ManagedTerrain>(memory, _views);
        const bool resident360 = HasResident360();
        uint32_t rotation = 0;
        for (auto& depth : pass._extra) {
            depth._area = area;
            depth._scissor = area;
            depth._targets = &targets;
            depth._atlas = pass._atlas;
            depth._vertexParams.ExtendedColor = pass._vertexParams.ExtendedColor;
            if (resident360) {
                if (!depth.CreateResident(memory, *this, layer, rotation++)) return false;
            } else {
                depth.Cull(memory, pass, rotation++);
            }
        }
    }
    if (pass._args.empty() && std::ranges::all_of(pass._extra, [](const ManagedTerrain& extra) { return extra._args.empty(); })) {
        return layer != LUCIORA_TRANSLUCENT;
    }
    result = &pass;
    return true;
}

bool WorldRenderer::ExtraDepthOnly(
    std::pmr::memory_resource& memory,
    uint32_t layer,
    const RasterPassTargets& targets,
    radray::Rect area,
    ManagedTerrain*& result) {
    result = nullptr;
    if (!HasResident360() || !_views || layer >= LUCIORA_TRANSLUCENT || (_drawn & (1u << layer)) != 0u) {
        return true;
    }
    auto& pass = FrameArray<ManagedTerrain>(memory, 1).front();
    pass._world = this;
    pass._area = area;
    pass._scissor = area;
    pass._targets = &targets;
    const auto& layerState = _layerAtlasState[layer];
    pass._cutout = layer == LUCIORA_CUTOUT;
    pass._vertexParams.ExtendedColor = layerState.ExtendedColor ? 1u : 0u;
    pass._atlas.Texture = layerState.Atlas;
    pass._atlas.Binding.Sampling = layerState.Sampling;
    pass._atlas.Binding.Format = static_cast<uint8_t>(layerState.SamplerFormat & 63u);
    pass._extra = FrameArray<ManagedTerrain>(memory, _views);
    uint32_t rotation = 0u;
    bool any = false;
    for (auto& depth : pass._extra) {
        depth._area = area;
        depth._scissor = area;
        depth._targets = &targets;
        depth._atlas = pass._atlas;
        depth._vertexParams.ExtendedColor = pass._vertexParams.ExtendedColor;
        if (!depth.CreateResident(memory, *this, layer, rotation++)) return false;
        any |= !depth._args.empty();
    }
    if (any) {
        result = &pass;
    }
    return true;
}

void ManagedTerrain::MakeVertexInput(
    bool depthOnly,
    radray::vector<radray::gpu::VertexBufferLayout>& layouts,
    radray::vector<radray::gpu::VertexAttribute>& attributes) {
    using radray::gpu::VertexFormat;
    using radray::gpu::VertexStepMode;
    constexpr uint32_t kSlot = 0u;
    layouts.push_back({kSlot, sizeof(TerrainHeader), VertexStepMode::Instance});
    attributes.push_back({kSlot, 0u, "ATTR", 0u, VertexFormat::SINT32X3, 0u});
    if (!depthOnly) {
        attributes.push_back({kSlot, 12u, "ATTR", 1u, VertexFormat::FLOAT32, 1u});
    }
    attributes.push_back({kSlot, 16u, "ATTR", 2u, VertexFormat::UINT32X3, 2u});
}

void ManagedTerrain::MakeClusterVertexInput(
    radray::vector<radray::gpu::VertexBufferLayout>& layouts,
    radray::vector<radray::gpu::VertexAttribute>& attributes,
    ClusterVertexInputMode mode) {
    using radray::gpu::VertexFormat;
    using radray::gpu::VertexStepMode;
    constexpr uint32_t kSlot = 0u;
    layouts.push_back({kSlot, sizeof(shaders::TitanClusterInstanceData), VertexStepMode::Instance});
    attributes.push_back({kSlot, 0u, "ATTR", 0u, VertexFormat::SINT32X3, 0u});
    if (mode == ClusterVertexInputMode::VisBuffer) {
        attributes.push_back({kSlot, 12u, "ATTR", 1u, VertexFormat::UINT32, 1u});
        attributes.push_back({kSlot, 16u, "ATTR", 2u, VertexFormat::UINT32X4, 2u});
    } else if (mode == ClusterVertexInputMode::Forward) {
        attributes.push_back({kSlot, 32u, "ATTR", 1u, VertexFormat::FLOAT32, 1u});
        attributes.push_back({kSlot, 16u, "ATTR", 2u, VertexFormat::UINT32X4, 2u});
    } else {
        attributes.push_back({kSlot, 16u, "ATTR", 1u, VertexFormat::UINT32X4, 1u});
    }
}

bool ManagedTerrain::Create(std::pmr::memory_resource& memory, WorldRenderer& world, uint32_t layer) {
    _depth = false;
    _ownsData = true;
    const bool needCullBounds = layer != LUCIORA_TRANSLUCENT && world._views != 0u && !world.HasResident360();
    return PackLayers(memory, world, layer, world._view, world._layers, needCullBounds);
}

bool ManagedTerrain::CreateResident(std::pmr::memory_resource& memory, WorldRenderer& world, uint32_t layer, uint32_t rotation) {
    _depth = true;
    _ownsData = true;
    const auto rotated = DepthView(world._view, rotation);
    std::pmr::vector<VisibleLayer> resident(&memory);
    world._scene->CollectResident(rotated, static_cast<luciora_terrain_layer>(layer), resident);
    return PackLayers(memory, world, layer, rotated, resident, false);
}

bool ManagedTerrain::PackLayers(
    std::pmr::memory_resource& memory,
    WorldRenderer& world,
    uint32_t layer,
    const luciora_world_view_desc& view,
    std::span<const VisibleLayer> sourceLayers,
    bool trackBoundsForCull) {
    RADRAY_PROFILE_SCOPE_N("Luciora.WorldRenderer.Pack");
    _world = &world;
    _layer = layer;
    const auto start = Clock::now();
    std::copy_n(view.projection, 16, _vertexParams.Projection);
    std::copy_n(view.view_rotation, 16, _vertexParams.Rotation);
    std::copy_n(view.camera_block, 3, _vertexParams.Camera);
    std::copy_n(view.camera_fraction, 3, _vertexParams.Fraction);
    std::copy_n(view.fog_color, 4, _pixelParams.Color);
    std::copy_n(view.fog_distances, 4, _pixelParams.Fog);
    _cutout = layer == LUCIORA_CUTOUT;
    _translucent = layer == LUCIORA_TRANSLUCENT;
    _pixelParams.Cutoff = _translucent ? 0.1f : _cutout ? 0.5f
                                                        : 0.0f;
    _pixelParams.UseRgss = world._rgss;
    _pixelParams.Pixel[0] = 1.0f / float(_atlas.Texture->Desc.Width);
    _pixelParams.Pixel[1] = 1.0f / float(_atlas.Texture->Desc.Height);

    struct Entry {
        const VisibleLayer* Item;
        uint32_t Group;
        uint32_t PageSlot;
    };

    auto entries = Scratch<Entry>(memory, sourceLayers.size());
    size_t n = 0;
    uint32_t maxQuads = 0;
    std::pmr::vector<Batch> batches(&memory);
    const size_t width = world._resources.size() + 1;
    auto groups = FrameArray<uint32_t>(memory, width);
    for (size_t i = 0; i < sourceLayers.size(); ++i) {
        const auto& item = sourceLayers[_translucent ? sourceLayers.size() - 1 - i : i];
        const auto& desc = *item.Layer;
        if (desc.layer != layer) continue;
        const bool isSlim = desc.format == LUCIORA_TERRAIN_VANILLA_SLIM;
        const bool isTitan = desc.format == LUCIORA_TERRAIN_TITAN_CLUSTER_SOA;
        if (n == 0) {
            _slim = isSlim;
            _titan = isTitan;
        } else if (_slim != isSlim || _titan != isTitan) {
            return false;
        }

        const auto arenaId = world.ResourceIndex(desc.heap_resource_id);
        auto* arena = arenaId ? world._resources[arenaId - 1].Buffer : nullptr;
        if (!arena || !(arena->Usage & LUCIORA_GPU_BUFFER_TEXEL) || !BufferContainsRange(*arena, desc.byte_offset, desc.byte_size)) return false;
        uint32_t pageSlot = 0u;
        if (world._bindless) {
            pageSlot = world.RegisterTerrainPage(arenaId);
            if (pageSlot == UINT32_MAX) return false;
        }
        uint32_t group = 0u;
        if (_translucent) {
            const auto indexId = world.ResourceIndex(desc.index_resource_id);
            auto* index = indexId ? world._resources[indexId - 1].Buffer : nullptr;
            if (!index || !(index->Usage & LUCIORA_GPU_BUFFER_INDEX) || desc.index_count != desc.face_count * 6 ||
                !BufferContainsRange(*index, desc.index_byte_offset, desc.index_byte_size)) return false;
            const auto stride = desc.index_byte_size / desc.index_count;
            if ((stride != 2 && stride != 4) || desc.index_byte_size % desc.index_count || desc.index_byte_offset % stride) return false;
            // Reverse both vanilla group and draw order. Never join nonadjacent runs; under Bindless only index arena/stride splits batches.
            const bool split = batches.empty() || (!world._bindless && batches.back().Arena != arena) ||
                               batches.back().IndexArena != index || batches.back().IndexStride != stride;
            if (split) {
                auto& batch = batches.emplace_back();
                batch.Arena = world._bindless ? nullptr : arena;
                batch.IndexArena = index;
                batch.IndexStride = uint32_t(stride);
            }
            group = uint32_t(batches.size() - 1);
        } else if (desc.index_resource_id) {
            return false;
        } else if (world._bindless) {
            if (batches.empty()) batches.emplace_back();
            group = 0u;
        } else {
            auto& id = groups[arenaId];
            if (!id) {
                batches.emplace_back().Arena = arena;
                id = uint32_t(batches.size());
            }
            group = id - 1;
        }
        ++batches[group].Count;
        entries[n++] = {&item, group, pageSlot};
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
    if (trackBoundsForCull) {
        _ranges = Scratch<Range>(memory, n);
        _bounds = Scratch<FrustumBlock>(memory, (n + FrustumBlock::kWidth - 1) / FrustumBlock::kWidth);
        _bounds.back() = {};
    }
    // Pack one indirect stream per page in the order supplied by the main view.
    for (const auto& entry : entries.first(n)) {
        auto& group = _batches[entry.Group];
        sorted[group.First + group.Count++] = entry;
    }
    const bool titanClustered = _titan && !_translucent;
    size_t capacity = _translucent ? n : n * LUCIORA_BUCKET_COUNT;
    if (titanClustered) {
        size_t clusterCap = 0u;
        for (const auto& entry : entries.first(n)) {
            const auto& d = *entry.Item->Layer;
            for (uint32_t b = 0u; b < LUCIORA_BUCKET_COUNT; ++b) {
                if (!(entry.Item->Mask & (1u << b))) continue;
                const uint32_t qCount = d.buckets[b].quad_count;
                if (qCount) clusterCap += (qCount + 63u) / 64u;
            }
        }
        capacity = clusterCap;
    }
    auto args = Scratch<TerrainArgument>(memory, capacity);
    auto headers = titanClustered ? std::span<TerrainHeader>{} : Scratch<TerrainHeader>(memory, capacity);
    auto clusters = titanClustered ? Scratch<shaders::TitanClusterInstanceData>(memory, capacity)
                                   : std::span<shaders::TitanClusterInstanceData>{};
    uint32_t count = 0;
    for (auto& group : _batches) {
        const auto items = sorted.subspan(group.First, group.Count);
        group.Start = group.First;
        group.Items = group.Count;
        group.First = count;
        uint32_t row = group.Start;
        for (const auto& entry : items) {
            auto* item = entry.Item;
            if (titanClustered) {
                const uint32_t rowStart = count;
                if (!_ranges.empty()) {
                    auto& block = _bounds[row / FrustumBlock::kWidth];
                    const auto lane = row % FrustumBlock::kWidth;
                    for (unsigned a = 0; a < 3; ++a) {
                        float origin = float(int64_t(item->Section->origin[a]) - view.camera_block[a]) - view.camera_fraction[a];
                        block.Min[a][lane] = origin + item->Section->min_xyz[a];
                        block.Max[a][lane] = origin + item->Section->max_xyz[a];
                    }
                }
                const float vis = VisibleScene::Visibility(item->Section->fade_start_ms, world._now, world._fade);
                if (!EmitTitanClustersForLayer(*item, entry.PageSlot, vis, _cutout, _vertexParams.ExtendedColor != 0u, clusters, args, count)) {
                    return false;
                }
                if (!_ranges.empty()) {
                    auto& range = _ranges[row++];
                    range.First = rowStart;
                    range.Count = count - rowStart;
                }
                continue;
            }
            std::array<TerrainArgument, LUCIORA_BUCKET_COUNT> temp;
            const auto length = VisibleScene::Emit(*item, count, temp);
            if (count + length > capacity || (_translucent && length != 1)) return false;
            if (!_ranges.empty()) {
                auto& block = _bounds[row / FrustumBlock::kWidth];
                const auto lane = row % FrustumBlock::kWidth;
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
                headers[count].PageSlot = entry.PageSlot;
                ++count;
            }
        }
        group.Count = count - group.First;
    }
    _headers = titanClustered ? std::span<TerrainHeader>{} : headers.first(count);
    _titanClusters = titanClustered ? clusters.first(count) : std::span<shaders::TitanClusterInstanceData>{};
    _args = args.first(count);
    if (!_translucent && count) world._maxQuads = std::max(world._maxQuads, titanClustered ? 64u : maxQuads);
    _planNs = Elapsed(start);
    return true;
}

void ManagedTerrain::Cull(std::pmr::memory_resource& memory, const ManagedTerrain& source, uint32_t rotation) {
    RADRAY_PROFILE_SCOPE_N("Luciora.WorldRenderer.DepthCull");
    const auto start = Clock::now();
    _world = source._world;
    _vertexParams = source._vertexParams;
    _pixelParams = source._pixelParams;
    _atlas = source._atlas;
    _cutout = source._cutout;
    _slim = source._slim;
    _titan = source._titan;
    _depth = true;
    _ownsData = false;
    _batches = FrameArray<Batch>(memory, source._batches.size());
    const auto view = DepthView(_world->_view, rotation);
    std::copy_n(view.view_rotation, 16, _vertexParams.Rotation);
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
    metrics.terrain_upload_bytes += _args.size_bytes() + _headers.size_bytes() + _titanClusters.size_bytes();
    for (const auto& extra : _extra) extra.Measure(metrics);
}

bool ManagedTerrain::Upload(radray::RDGBuilder& graph) {
    if (_uploaded) return true;
    _uploaded = true;
    if (_args.empty()) return true;
    if (_world->_bindless && !_world->UploadBindless(graph)) return false;
    if (_titan && !_world->_bindless) {
        RADRAY_ERR_LOG("TITAN_CLUSTER_SOA terrain requires DescriptorIndexing (bindless)");
        return false;
    }
    const uint32_t globalCount = _world->_bindless ? 1u : std::max<uint32_t>(1u, static_cast<uint32_t>(_batches.size()));
    const bool depthOnly = _depth || (_targets && _targets->Formats.empty());
    if (depthOnly) {
        const uint32_t filterMode = _cutout ? EncodeAtlasFilterMode(_atlas.Binding) : 0u;
        if (_titan) {
            if (_cutout) {
                auto program = _world->_luisa->Acquire(shaders::TitanCutoutDepthShaderDesc(filterMode));
                if (!program) return false;
                _program = program.Object();
            } else {
                auto program = _world->_luisa->Acquire(shaders::TitanDepthShaderDesc());
                if (!program) return false;
                _program = program.Object();
            }
        } else if (_world->_bindless) {
            if (_cutout) {
                auto program = _world->_luisa->Acquire(_slim ? shaders::TerrainSlimBindlessCutoutDepthShaderDesc(filterMode)
                                                             : shaders::TerrainBindlessCutoutDepthShaderDesc(filterMode));
                if (!program) return false;
                _program = program.Object();
            } else {
                auto program = _world->_luisa->Acquire(_slim ? shaders::TerrainSlimBindlessDepthShaderDesc()
                                                             : shaders::TerrainBindlessDepthShaderDesc());
                if (!program) return false;
                _program = program.Object();
            }
        } else {
            if (_cutout) {
                auto program = _world->_luisa->Acquire(_slim ? shaders::TerrainSlimCutoutDepthShaderDesc(filterMode)
                                                             : shaders::TerrainCutoutDepthShaderDesc(filterMode));
                if (!program) return false;
                _program = program.Object();
            } else {
                auto program = _world->_luisa->Acquire(_slim ? shaders::TerrainSlimDepthShaderDesc()
                                                             : shaders::TerrainDepthShaderDesc());
                if (!program) return false;
                _program = program.Object();
            }
        }
        _globals = AllocateLuisaGlobalBuffer(graph, *_program, globalCount);
    } else {
        const bool hdr = _targets && _targets->Formats.size() == 2u;
        const uint32_t filterMode = EncodeAtlasFilterMode(_atlas.Binding);
        if (_titan && _translucent) {
            auto program = _world->_luisa->Acquire(
                hdr ? shaders::TitanTranslucentShaderDesc(filterMode)
                    : shaders::TitanTranslucentLdrShaderDesc(filterMode));
            if (!program) return false;
            _program = program.Object();
        } else if (_titan) {
            auto program = _world->_luisa->Acquire(
                hdr ? shaders::TitanHdrForwardShaderDesc(_cutout, filterMode)
                    : shaders::TitanLdrForwardShaderDesc(_cutout, filterMode));
            if (!program) return false;
            _program = program.Object();
        } else if (_world->_bindless) {
            const auto desc = SelectTerrainBindlessForwardDesc(_slim, _translucent, _cutout, hdr, filterMode);
            auto program = _world->_luisa->Acquire(desc);
            if (!program) return false;
            _program = program.Object();
        } else {
            const auto desc = SelectTerrainForwardDesc(_slim, _translucent, _cutout, hdr, filterMode);
            auto program = _world->_luisa->Acquire(desc);
            if (!program) return false;
            _program = program.Object();
        }
        if (_program) _globals = AllocateLuisaGlobalBuffer(graph, *_program, globalCount);
    }
    _arguments = graph.CreateDynamicBuffer({.MaxSize = _args.size_bytes(), .Usage = radray::gpu::BufferUse::Indirect, .Residency = ResolveDynamicBufferResidency()},
                                           radray::RDGUploadSource::BorrowedBytes(std::as_bytes(_args)));
    if (!_ownsData) return true;
    if (_titan && !_translucent) {
        _instances = graph.CreateDynamicBuffer({.MaxSize = _titanClusters.size_bytes(), .Usage = radray::gpu::BufferUse::Vertex, .Residency = ResolveDynamicBufferResidency()},
                                               radray::RDGUploadSource::BorrowedBytes(std::as_bytes(_titanClusters)));
    } else {
        _instances = graph.CreateDynamicBuffer({.MaxSize = _headers.size_bytes(), .Usage = radray::gpu::BufferUse::Vertex, .Residency = ResolveDynamicBufferResidency()},
                                               radray::RDGUploadSource::BorrowedBytes(std::as_bytes(_headers)));
    }
    for (auto& batch : _batches) {
        if (!_world->_bindless && batch.Arena) batch.Data = ImportBuffer(*batch.Arena, graph);
        if (batch.IndexArena) batch.Indices = ImportBuffer(*batch.IndexArena, graph);
    }
    return true;
}

bool WorldRenderer::ImportIndices(radray::RDGBuilder& graph, radray::gpu::Device& device, radray::IntrusivePtr<radray::GpuBuffer>& resident, uint64_t& uploaded) {
    if (!_maxQuads) return true;
    if (resident && resident->GetDesc().Size >= _maxQuads * kQuadIndexBytes) {
        _indices = graph.ImportPersistentOwned(resident);
        return true;
    }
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
    resident = buffer.Release();
    resident->GetBuffer()->SetDebugName("ManagedTerrain.QuadIndices");
    _indices = graph.ImportPersistentOwned(resident);
    graph.UploadBuffer(_indices, 0, radray::RDGUploadSource::Generated(bytes, capacity, +[](const uint32_t& quads, radray::RDGUploadWriteContext& context) noexcept { return WriteQuadIndices(context.Bytes, quads); }));
    graph.MarkOutput(_indices);
    uploaded = bytes;
    return true;
}

bool WorldRenderer::SetupGraph(radray::RDGBuilder& graph, FrameTextureImports& imports, ManagedTerrain& terrain, bool skipMainUpload) {
    if (terrain._graphSetup) return true;
    terrain._graphSetup = true;
    bool needMainUpload = !skipMainUpload;
    if (skipMainUpload) {
        for (const auto& pass : terrain._extra) {
            if (!pass._args.empty() && !pass._ownsData) {
                needMainUpload = true;
                break;
            }
        }
    }
    if (needMainUpload) {
        if (!terrain.Upload(graph)) return false;
    } else if (_bindless && !UploadBindless(graph)) {
        return false;
    }
    uint32_t view = 0;
    for (auto& pass : terrain._extra) {
        auto index = view++;
        if (pass._args.empty()) continue;
        const auto start = Clock::now();
        if (pass._cutout && pass._atlas.Texture) {
            pass._atlas.Handle = imports.ImportSample(*pass._atlas.Texture);
        }
        if (!pass._ownsData) {
            pass._instances = terrain._instances;
        }
        if (!pass.Upload(graph)) return false;
        if (!pass._ownsData) {
            for (size_t i = 0; i < pass._batches.size(); ++i) {
                pass._batches[i].Data = terrain._batches[i].Data;
            }
        }
        if (!pass.Depth(graph, index)) return false;
        pass._planNs += Elapsed(start);
    }
    return true;
}

void UploadClusterBufferChunked(
    radray::RDGBuilder& graph,
    std::pmr::memory_resource& scratch,
    radray::RDGBufferHandle dst,
    std::pmr::vector<shaders::TitanClusterInstanceData>&& clusters) {
    const uint64_t totalBytes = uint64_t{clusters.size()} * sizeof(shaders::TitanClusterInstanceData);
    if (totalBytes == 0u) return;
    constexpr uint64_t kChunkBytes = 2u << 20;
    if (totalBytes <= kChunkBytes) {
        graph.UploadBuffer(
            dst,
            0u,
            radray::RDGUploadSource::Generated(
                totalBytes,
                std::move(clusters),
                +[](const std::pmr::vector<shaders::TitanClusterInstanceData>& src, radray::RDGUploadWriteContext& ctx) noexcept {
                    const uint64_t bytes = uint64_t{src.size()} * sizeof(shaders::TitanClusterInstanceData);
                    if (ctx.Bytes.size() < bytes) return false;
                    std::memcpy(ctx.Bytes.data(), src.data(), static_cast<size_t>(bytes));
                    return true;
                }));
        return;
    }
    struct SharedClusterPayload {
        std::pmr::vector<shaders::TitanClusterInstanceData> Data;
    };
    struct ClusterChunkRef {
        std::shared_ptr<SharedClusterPayload> Payload;
        uint64_t Offset{};
        uint64_t Size{};
    };
    auto shared = std::allocate_shared<SharedClusterPayload>(
        std::pmr::polymorphic_allocator<SharedClusterPayload>{&scratch},
        SharedClusterPayload{std::move(clusters)});
    for (uint64_t offset = 0u; offset < totalBytes; offset += kChunkBytes) {
        const uint64_t chunk = std::min(kChunkBytes, totalBytes - offset);
        graph.UploadBuffer(
            dst,
            offset,
            radray::RDGUploadSource::Generated(
                chunk,
                ClusterChunkRef{shared, offset, chunk},
                +[](const ClusterChunkRef& ref, radray::RDGUploadWriteContext& ctx) noexcept {
                    if (!ref.Payload || ctx.Bytes.size() < ref.Size) return false;
                    const auto* srcBytes = reinterpret_cast<const std::byte*>(ref.Payload->Data.data());
                    std::memcpy(ctx.Bytes.data(), srcBytes + ref.Offset, static_cast<size_t>(ref.Size));
                    return true;
                }));
    }
}

void ManagedTerrain::Import(radray::RDGBuilder&, FrameTextureImports& imports) {
    _atlas.Handle = imports.ImportSample(*_atlas.Texture);
    _light.Handle = imports.ImportSample(*_light.Texture);
    for (auto& image : _background)
        if (image.Texture) image.Handle = imports.ImportSample(*image.Texture);
}

template <class Builder>
void ManagedTerrain::Declare(Builder& pass) const {
    if (_args.empty()) return;
    using radray::gpu::BufferSyncState;
    if (_globals.IsValid()) pass.ReadBuffer(_globals.Buffer, BufferSyncState::ShaderRead());
    pass.ReadBuffer(_instances, BufferSyncState::Vertex());
    pass.ReadBuffer(_arguments, BufferSyncState::Indirect());
    if (!_translucent) pass.ReadBuffer(_world->_indices, BufferSyncState::Index());
    if (_world->_bindless) {
        if (_world->_bindlessSlotTable.IsValid()) pass.ReadBuffer(_world->_bindlessSlotTable, BufferSyncState::ShaderRead());
        if (_world->_bindlessBufferMeta.IsValid()) pass.ReadBuffer(_world->_bindlessBufferMeta, BufferSyncState::ShaderRead());
        for (uint32_t i = 0; i < _world->_terrainPageCount; ++i) {
            pass.ReadBuffer(_world->_terrainPageHandles[i], BufferSyncState::ShaderRead());
        }
        if (_translucent) {
            for (const auto& batch : _batches) pass.ReadBuffer(batch.Indices, BufferSyncState::Index());
        }
    } else {
        for (size_t i = 0; i < _batches.size(); ++i) {
            const auto& batch = _batches[i];
            pass.ReadBuffer(batch.Data, BufferSyncState::ShaderRead());
            if (_translucent) pass.ReadBuffer(batch.Indices, BufferSyncState::Index());
        }
    }
    if ((!_depth || _cutout) && _atlas.Handle.IsValid()) pass.ReadTexture(_atlas.Handle);
    if (!_depth) {
        if (_light.Handle.IsValid()) pass.ReadTexture(_light.Handle);
        for (const auto& image : _background)
            if (image.Texture && image.Handle.IsValid()) pass.ReadTexture(image.Handle);
    }
}
template void ManagedTerrain::Declare(radray::RDGRasterPassBuilder&) const;
template void ManagedTerrain::Declare(radray::RDGTiledStageBuilder&) const;

radray::RDGTextureHandle WorldRenderer::DepthTarget(radray::RDGBuilder& graph, uint32_t view, uint32_t width, uint32_t height) {
    auto& depth = _depthTargets[view];
    if (!depth.IsValid()) {
        depth = graph.CreateTexture({.Dim = radray::gpu::TextureDimension::Dim2D,
                                     .Width = width,
                                     .Height = height,
                                     .DepthOrArraySize = 1,
                                     .MipLevels = 1,
                                     .SampleCount = 1,
                                     .Format = radray::gpu::TextureFormat::D32_FLOAT,
                                     .Usage = radray::gpu::TextureUse::DepthStencilWrite | radray::gpu::TextureUse::CopySource});
        graph.AddClearDepthStencil(depth, {0, 0}, true, false);
        graph.MarkOutput(depth);
    }
    return depth;
}

radray::RDGTextureHandle WorldRenderer::DepthTargetHandle(uint32_t view) const noexcept {
    return view < 4u ? _depthTargets[view] : radray::RDGTextureHandle{};
}

bool ManagedTerrain::Depth(radray::RDGBuilder& graph, uint32_t view) {
    auto depth = _world->DepthTarget(graph, view, _targets->Width, _targets->Height);
    struct Stage {
        ManagedTerrain* Pass;
    };
    auto pass = graph.AddRasterPass(
        _cutout ? "Depth.Cutout" : "Depth.VanillaPacked", Stage{this},
        [](auto& builder, Stage& data) { data.Pass->Declare(builder); },
        +[](const Stage& data, radray::RDGRasterPassContext& ctx) noexcept {
            const auto area = data.Pass->_area;
            ctx.GetEncoder().SetViewport({float(area.X), float(area.Y), float(area.Width), float(area.Height), 0, 1});
            ctx.GetEncoder().SetScissor(area);
            return data.Pass->Record(ctx.GetEncoder());
        },
        +[](Stage& data, radray::RDGPrepareContext& ctx) noexcept {
            return data.Pass->Prepare(ctx, radray::gpu::TextureFormat::D32_FLOAT);
        });
    pass.SetRenderArea(_area);
    pass.SetDepthStencil(depth, radray::gpu::TextureSyncState::DepthStencilWrite(),
                         radray::gpu::LoadAction::Load, radray::gpu::StoreAction::Store,
                         radray::gpu::LoadAction::DontCare, radray::gpu::StoreAction::Discard, {0, 0});
    return true;
}

bool ManagedTerrain::IsTranslucent() const noexcept { return _translucent; }
bool ManagedTerrain::IsTitan() const noexcept { return _titan; }
bool ManagedTerrain::IsCutout() const noexcept { return _cutout; }
bool ManagedTerrain::IsExtendedColor() const noexcept { return _vertexParams.ExtendedColor != 0u; }
radray::Rect ManagedTerrain::Scissor() const noexcept { return _scissor; }
uint32_t ManagedTerrain::AtlasFilterMode() const noexcept { return EncodeAtlasFilterMode(_atlas.Binding); }
luciora_gpu_texture_sampling ManagedTerrain::AtlasSampling() const noexcept { return ClampedAtlasSampling(_atlas); }
const ManagedTerrain::Image& ManagedTerrain::AtlasImage() const noexcept { return _atlas; }
const ManagedTerrain::Image& ManagedTerrain::LightImage() const noexcept { return _light; }
std::span<const shaders::TitanClusterInstanceData> ManagedTerrain::TitanClusters() const noexcept { return _titanClusters; }
std::span<const TerrainArgument> ManagedTerrain::TitanArgs() const noexcept { return _args; }
radray::RDGBufferHandle ManagedTerrain::ArgumentsHandle() const noexcept { return _arguments; }

bool ManagedTerrain::Prepare(radray::RDGPrepareContext& ctx, radray::gpu::TextureFormat depth) noexcept {
    return PrepareInto(ctx, *_targets, depth, _prepared);
}

template <class BindPageFn>
bool ManagedTerrain::PrepareCustom(
    radray::RDGPrepareContext& ctx,
    radray::gpu::GraphicsPipelineState* pso,
    radray::gpu::ShaderParameterSet* samplerSet,
    bool hasPushConstants,
    std::array<uint32_t, 4> pushConstants,
    BindPageFn&& bindPage,
    PreparedTerrainDraw& out) const noexcept try {
    out = {};
    if (!pso) return false;
    out.Pso = pso;
    out.SamplerSet = samplerSet;
    out.HasPushConstants = hasPushConstants;
    out.PushConstants = pushConstants;
    out.InstanceView = {0u, FrameVertexView(ctx.ResolveBuffer(_instances))};
    if (!_translucent) out.IndexView = FrameIndexView(ctx.ResolveBuffer(_world->_indices));
    out.Indirect = ctx.ResolveBuffer(_arguments);

    auto& memory = ctx.GetSlot().GetMemoryResource();
    out.BatchSets = FrameArray<radray::gpu::ShaderParameterSet*>(memory, _batches.size());
    for (size_t i = 0; i < _batches.size(); ++i) {
        if (!_batches[i].Count) continue;
        out.BatchSets[i] = bindPage(i, _batches[i].Data);
        if (!out.BatchSets[i]) return false;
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
    AbortUnexpectedException("ManagedTerrain::PrepareCustom");
}

bool ManagedTerrain::PrepareInto(
    radray::RDGPrepareContext& ctx,
    const RasterPassTargets& targets,
    radray::gpu::TextureFormat depth,
    PreparedTerrainDraw& out) const noexcept try {
    out = {};
    if (_args.empty()) return true;
    auto& luisa = *_world->_luisa;
    const bool depthOnly = _depth || targets.Formats.empty();
    const bool hdr = targets.Formats.size() == 2u;

    static const bool announced = []() {
        RADRAY_INFO_LOG("Luciora WorldRenderer active");
        return true;
    }();
    (void)announced;

    LuisaGraphicsKey key{};
    key.Primitive.FaceClockwise = radray::gpu::FrontFace::CW;
    key.Primitive.Cull = radray::gpu::CullMode::Back;
    SetPolygonMode(key.Primitive, luisa.Caps().NarrowQuadrilateralLines, !_depth && _world->_wireframe);
    if (!depthOnly) {
        for (auto format : targets.Formats) {
            key.ColorTargets.push_back(radray::gpu::ColorTargetState::Default(format));
        }
    }
    if (_translucent && !_world->_wireframe && !key.ColorTargets.empty()) {
        using radray::gpu::BlendFactor;
        using radray::gpu::BlendOperation;
        key.ColorTargets[0].Blend = radray::gpu::BlendState{
            {BlendFactor::SrcAlpha, BlendFactor::OneMinusSrcAlpha, BlendOperation::Add},
            {BlendFactor::One, BlendFactor::OneMinusSrcAlpha, BlendOperation::Add}};
    }
    key.DepthStencil = radray::gpu::DepthStencilState{
        .Format = depth,
        .DepthCompare = radray::gpu::CompareFunction::GreaterEqual};
    key.DepthStencil->DepthTestEnable = true;
    key.DepthStencil->DepthWriteEnable = true;
    if (_titan && !_world->_bindless) {
        RADRAY_ERR_LOG("TITAN_CLUSTER_SOA terrain requires DescriptorIndexing (bindless)");
        return false;
    }
    if (_titan && !_translucent) {
        MakeClusterVertexInput(key.VertexLayouts, key.VertexAttributes,
                               depthOnly ? ClusterVertexInputMode::Depth : ClusterVertexInputMode::Forward);
    } else {
        MakeVertexInput(depthOnly, key.VertexLayouts, key.VertexAttributes);
    }
    if (!_depth && targets.Stage) {
        key.TiledLayout = targets.Stage->Layout.get();
        key.TiledStageIndex = targets.Stage->Index;
    }

    if (depthOnly) {
        if (_cutout) {
            const auto atlasSampling = ClampedAtlasSampling(_atlas);
            auto* atlasView = GetSamplingView(ctx, *_atlas.Texture, _atlas.Handle, atlasSampling);
            if (!atlasView) return false;
            const uint32_t atlasAniso = std::max(1u, _atlas.Binding.Sampling.max_anisotropy);
            const LuisaTextureInput atlasInput{.Texture = _atlas.Handle, .MaxAnisotropy = atlasAniso, .ExplicitReadView = atlasView};
            if (_titan && _world->_bindless) {
                LuisaRasterProgram<shaders::TitanCutoutDepthSignature> program{_program};
                if (!program) return false;
                auto* pso = program.Graphics(key);
                if (!pso) {
                    RADRAY_ERR_LOG("Titan cutout depth PSO rejected");
                    return false;
                }
                auto* heapSet = _world->PrepareBindlessHeap(ctx, program.Object()->BindlessBufferLayout());
                if (!heapSet) return false;
                shaders::TitanVisBufferParams vp{};
                std::copy_n(_vertexParams.Projection, 16, vp.Projection);
                std::copy_n(_vertexParams.Rotation, 16, vp.Rotation);
                std::copy_n(_vertexParams.Camera, 3, vp.Camera);
                vp.ExtendedColor = _vertexParams.ExtendedColor;
                std::copy_n(_vertexParams.Fraction, 3, vp.Fraction);
                vp.UseRgss = _pixelParams.UseRgss;
                std::copy_n(_pixelParams.Pixel, 2, vp.PixelSize);
                vp.Cutoff = _pixelParams.Cutoff;
                const shaders::TitanVisCutoutPixelParams pp{
                    {_pixelParams.Pixel[0], _pixelParams.Pixel[1]},
                    _pixelParams.Cutoff,
                    _pixelParams.UseRgss};
                const LuisaBindlessInput pagesInput{
                    .SlotTable = _world->_bindlessSlotTable,
                    .BufferMetadata = _world->_bindlessBufferMeta,
                    .SlotCount = _world->_terrainPageCount,
                    .BufferHeapSet = heapSet};
                LuisaPreparedBinding prepared{};
                if (!PrepareLuisaBinding(ctx, BindLuisaArgs(program, vp, pagesInput, pp, atlasInput), _globals, 0u, prepared)) return false;
                const bool ok = PrepareCustom(
                    ctx, pso, prepared.Group1, prepared.PushBytes > 0u, {0u, 0u, 0u, 0u},
                    [&](size_t, radray::RDGBufferHandle) noexcept { return prepared.Group0; },
                    out);
                out.BindlessBufferSet = prepared.Group2;
                return ok;
            }
            if (_world->_bindless) {
                LuisaRasterProgram<shaders::TerrainBindlessCutoutDepthSignature> program{_program};
                if (!program) return false;
                auto* pso = program.Graphics(key);
                if (!pso) {
                    RADRAY_ERR_LOG("World bindless cutout depth PSO rejected");
                    return false;
                }
                auto* heapSet = _world->PrepareBindlessHeap(ctx, program.Object()->BindlessBufferLayout());
                if (!heapSet) return false;
                const LuisaBindlessInput pagesInput{
                    .SlotTable = _world->_bindlessSlotTable,
                    .BufferMetadata = _world->_bindlessBufferMeta,
                    .SlotCount = _world->_terrainPageCount,
                    .BufferHeapSet = heapSet};
                LuisaPreparedBinding prepared{};
                if (!PrepareLuisaBinding(ctx, BindLuisaArgs(program, _vertexParams, pagesInput, _pixelParams, atlasInput), _globals, 0u, prepared)) return false;
                const bool ok = PrepareCustom(
                    ctx, pso, prepared.Group1, prepared.PushBytes > 0u, {0u, 0u, 0u, 0u},
                    [&](size_t, radray::RDGBufferHandle) noexcept { return prepared.Group0; },
                    out);
                out.BindlessBufferSet = prepared.Group2;
                return ok;
            }
            LuisaRasterProgram<shaders::TerrainCutoutDepthSignature> program{_program};
            if (!program) return false;
            auto* pso = program.Graphics(key);
            if (!pso) {
                RADRAY_ERR_LOG("World cutout depth PSO rejected");
                return false;
            }
            auto* samplerSet = program.Artifact().HasSamplerHeap ? luisa.SamplerSet(false, atlasAniso) : nullptr;
            if (program.Artifact().HasSamplerHeap && !samplerSet) return false;
            const bool hasPush = program.Artifact().PushConstantBytes > 0u;
            return PrepareCustom(
                ctx, pso, samplerSet, hasPush, {0u, 0u, 0u, 0u},
                [&](size_t pageIndex, radray::RDGBufferHandle heapBuffer) -> radray::gpu::ShaderParameterSet* {
                    LuisaPreparedBinding prepared{};
                    const auto args = BindLuisaArgs(program, _vertexParams, LuisaBufferInput{.Buffer = heapBuffer}, _pixelParams, atlasInput);
                    if (!PrepareLuisaBinding(ctx, args, _globals, static_cast<uint32_t>(pageIndex), prepared)) {
                        return nullptr;
                    }
                    return prepared.Group0;
                },
                out);
        }
        if (_titan && _world->_bindless) {
            LuisaRasterProgram<shaders::TitanDepthSignature> program{_program};
            if (!program) return false;
            auto* pso = program.Graphics(key);
            if (!pso) {
                RADRAY_ERR_LOG("Titan depth PSO rejected");
                return false;
            }
            auto* heapSet = _world->PrepareBindlessHeap(ctx, program.Object()->BindlessBufferLayout());
            if (!heapSet) return false;
            shaders::TitanVisBufferParams vp{};
            std::copy_n(_vertexParams.Projection, 16, vp.Projection);
            std::copy_n(_vertexParams.Rotation, 16, vp.Rotation);
            std::copy_n(_vertexParams.Camera, 3, vp.Camera);
            vp.ExtendedColor = _vertexParams.ExtendedColor;
            std::copy_n(_vertexParams.Fraction, 3, vp.Fraction);
            vp.UseRgss = _pixelParams.UseRgss;
            std::copy_n(_pixelParams.Pixel, 2, vp.PixelSize);
            vp.Cutoff = _pixelParams.Cutoff;
            const LuisaBindlessInput pagesInput{
                .SlotTable = _world->_bindlessSlotTable,
                .BufferMetadata = _world->_bindlessBufferMeta,
                .SlotCount = _world->_terrainPageCount,
                .BufferHeapSet = heapSet};
            LuisaPreparedBinding prepared{};
            if (!PrepareLuisaBinding(ctx, BindLuisaArgs(program, vp, pagesInput), _globals, 0u, prepared)) return false;
            const bool ok = PrepareCustom(
                ctx, pso, prepared.Group1, prepared.PushBytes > 0u, {0u, 0u, 0u, 0u},
                [&](size_t, radray::RDGBufferHandle) noexcept { return prepared.Group0; },
                out);
            out.BindlessBufferSet = prepared.Group2;
            return ok;
        }
        if (_world->_bindless) {
            LuisaRasterProgram<shaders::TerrainBindlessDepthSignature> program{_program};
            if (!program) return false;
            auto* pso = program.Graphics(key);
            if (!pso) {
                RADRAY_ERR_LOG("World bindless depth PSO rejected");
                return false;
            }
            auto* heapSet = _world->PrepareBindlessHeap(ctx, program.Object()->BindlessBufferLayout());
            if (!heapSet) return false;
            LuisaPreparedBinding prepared{};
            const LuisaBindlessInput pagesInput{
                .SlotTable = _world->_bindlessSlotTable,
                .BufferMetadata = _world->_bindlessBufferMeta,
                .SlotCount = _world->_terrainPageCount,
                .BufferHeapSet = heapSet};
            const auto args = BindLuisaArgs(program, _vertexParams, pagesInput);
            if (!PrepareLuisaBinding(ctx, args, _globals, 0u, prepared)) return false;
            const bool ok = PrepareCustom(
                ctx, pso, prepared.Group1, prepared.PushBytes > 0u, {0u, 0u, 0u, 0u},
                [&](size_t, radray::RDGBufferHandle) noexcept { return prepared.Group0; },
                out);
            out.BindlessBufferSet = prepared.Group2;
            return ok;
        }
        LuisaRasterProgram<shaders::TerrainDepthSignature> program{_program};
        if (!program) return false;
        auto* pso = program.Graphics(key);
        if (!pso) {
            RADRAY_ERR_LOG("World depth PSO rejected");
            return false;
        }
        auto* samplerSet = program.Artifact().HasSamplerHeap ? luisa.SamplerSet(false, 1u) : nullptr;
        const bool hasPush = program.Artifact().PushConstantBytes > 0u;
        return PrepareCustom(
            ctx, pso, samplerSet, hasPush, {0u, 0u, 0u, 0u},
            [&](size_t pageIndex, radray::RDGBufferHandle heapBuffer) -> radray::gpu::ShaderParameterSet* {
                LuisaPreparedBinding prepared{};
                const auto args = BindLuisaArgs(program, _vertexParams, LuisaBufferInput{.Buffer = heapBuffer});
                if (!PrepareLuisaBinding(ctx, args, _globals, static_cast<uint32_t>(pageIndex), prepared)) {
                    return nullptr;
                }
                return prepared.Group0;
            },
            out);
    }

    const auto atlasSampling = ClampedAtlasSampling(_atlas);
    auto* atlasView = GetSamplingView(ctx, *_atlas.Texture, _atlas.Handle, atlasSampling);
    auto* lightView = GetSamplingView(ctx, *_light.Texture, _light.Handle, _light.Binding.Sampling);
    if (!atlasView || !lightView) return false;

    std::array<radray::gpu::TextureView*, 4> bgViews{};
    for (size_t i = 0; i < bgViews.size(); ++i) {
        if (_background[i].Texture) {
            bgViews[i] = GetSamplingView(ctx, *_background[i].Texture, _background[i].Handle, _background[i].Binding.Sampling);
            if (!bgViews[i]) return false;
        } else {
            bgViews[i] = atlasView;
        }
    }

    const uint32_t atlasAniso = std::max(1u, _atlas.Binding.Sampling.max_anisotropy);
    const LuisaTextureInput lightInput{.Texture = _light.Handle, .MaxAnisotropy = 1u, .ExplicitReadView = lightView};
    const LuisaTextureInput atlasInput{.Texture = _atlas.Handle, .MaxAnisotropy = atlasAniso, .ExplicitReadView = atlasView};
    const auto bgHandle = [&](size_t index) noexcept {
        return _background[index].Texture ? _background[index].Handle : _atlas.Handle;
    };
    const LuisaTextureInput skyInput{.Texture = bgHandle(0), .MaxAnisotropy = 1u, .ExplicitReadView = bgViews[0]};
    const LuisaTextureInput cloudsInput{.Texture = bgHandle(1), .MaxAnisotropy = 1u, .ExplicitReadView = bgViews[1]};
    const LuisaTextureInput cloudsDepthInput{.Texture = bgHandle(2), .MaxAnisotropy = 1u, .ExplicitReadView = bgViews[2]};
    const LuisaTextureInput waterInput{.Texture = bgHandle(3), .MaxAnisotropy = 1u, .ExplicitReadView = bgViews[3]};

    if (_world->_bindless) {
        LuisaRasterProgram<shaders::TerrainBindlessForwardSignature> program{_program};
        if (!program) return false;
        auto* pso = program.Graphics(key);
        if (!pso) {
            RADRAY_ERR_LOG("World bindless forward PSO rejected");
            return false;
        }
        auto* heapSet = _world->PrepareBindlessHeap(ctx, program.Object()->BindlessBufferLayout());
        if (!heapSet) return false;
        LuisaPreparedBinding prepared{};
        const LuisaBindlessInput pagesInput{
            .SlotTable = _world->_bindlessSlotTable,
            .BufferMetadata = _world->_bindlessBufferMeta,
            .SlotCount = _world->_terrainPageCount,
            .BufferHeapSet = heapSet};
        const auto args = BindLuisaArgs(
            program, _vertexParams, pagesInput, lightInput,
            _pixelParams, atlasInput, skyInput, cloudsInput, cloudsDepthInput, waterInput);
        if (!PrepareLuisaBinding(ctx, args, _globals, 0u, prepared)) return false;
        const bool ok = PrepareCustom(
            ctx, pso, prepared.Group1, prepared.PushBytes > 0u, {0u, 0u, 0u, 0u},
            [&](size_t, radray::RDGBufferHandle) noexcept { return prepared.Group0; },
            out);
        out.BindlessBufferSet = prepared.Group2;
        return ok;
    }

    const auto desc = SelectTerrainForwardDesc(
        _slim, _translucent, _cutout, hdr, EncodeAtlasFilterMode(_atlas.Binding));
    LuisaRasterProgram<shaders::TerrainForwardSignature> program{_program};
    if (!program) return false;
    auto* pso = program.Graphics(key);
    if (!pso) {
        RADRAY_ERR_LOG("World forward PSO '{}' rejected", desc.Id);
        return false;
    }
    auto* samplerSet = program.Artifact().HasSamplerHeap ? luisa.SamplerSet(false, atlasAniso) : nullptr;
    if (program.Artifact().HasSamplerHeap && !samplerSet) return false;
    const bool hasPush = program.Artifact().PushConstantBytes > 0u;

    return PrepareCustom(
        ctx, pso, samplerSet, hasPush, {0u, 0u, 0u, 0u},
        [&](size_t pageIndex, radray::RDGBufferHandle heapBuffer) -> radray::gpu::ShaderParameterSet* {
            LuisaPreparedBinding prepared{};
            const auto args = BindLuisaArgs(
                program, _vertexParams, LuisaBufferInput{.Buffer = heapBuffer}, lightInput,
                _pixelParams, atlasInput, skyInput, cloudsInput, cloudsDepthInput, waterInput);
            if (!PrepareLuisaBinding(ctx, args, _globals, static_cast<uint32_t>(pageIndex), prepared)) {
                return nullptr;
            }
            return prepared.Group0;
        },
        out);
} catch (...) {
    AbortUnexpectedException("ManagedTerrain::PrepareInto");
}

bool ManagedTerrain::Record(radray::gpu::GraphicsCommandEncoder& enc) const noexcept {
    return RecordPrepared(enc, _prepared);
}

bool ManagedTerrain::RecordPrepared(radray::gpu::GraphicsCommandEncoder& enc, const PreparedTerrainDraw& prepared) const noexcept {
    if (_args.empty()) return true;
    const auto start = Clock::now();
    enc.BindGraphicsPipelineState(prepared.Pso);
    if (prepared.SamplerSet) {
        enc.BindShaderParameterSet(1u, prepared.SamplerSet);
    }
    if (prepared.BindlessBufferSet) {
        enc.BindShaderParameterSet(2u, prepared.BindlessBufferSet);
    }
    if (prepared.HasPushConstants) {
        if (!enc.SetPushConstants(0u, 0u, std::as_bytes(std::span{prepared.PushConstants}))) return false;
    }
    if (!_translucent) enc.BindIndexBuffer(prepared.IndexView);
    enc.BindVertexBuffers({&prepared.InstanceView, 1});
    radray::gpu::ShaderParameterSet* boundSet = nullptr;
    for (size_t i = 0; i < _batches.size(); ++i) {
        const auto& batch = _batches[i];
        if (!batch.Count) continue;
        if (boundSet != prepared.BatchSets[i]) {
            boundSet = prepared.BatchSets[i];
            enc.BindShaderParameterSet(0u, boundSet);
        }
        if (_translucent) enc.BindIndexBuffer(prepared.BatchIndices[i]);
        enc.DrawIndexedIndirect(prepared.Indirect.Buffer.Get(), prepared.Indirect.Offset + uint64_t(batch.First) * sizeof(TerrainArgument), batch.Count);
    }
    _recordNs = Elapsed(start);
    return enc.IsValid();
}
}  // namespace luciora
