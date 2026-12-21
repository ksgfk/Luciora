#include <luciora/geometry/terrain_residency.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <span>
#include <unordered_map>
#include <utility>

#include <Eigen/Core>
#include <radray/logger.h>
#include <radray/profiler.h>
#include <radray/types.h>
#include <luciora/abi/exception.h>
#include <luciora/graph/frame_plan.h>
#include <luciora/graph/urp_lighting.h>

namespace luciora {
namespace {
template <class T>
bool Array(const T* p, uint32_t n, uint32_t limit = 1048576) {
    return n <= limit && (!n || p);
}

const TerrainWireframe* WireIndices(
    TerrainMesh& mesh,
    uint32_t mask,
    ElasticGeometryPool& pool,
    radray::FrameSlot& frameSlot,
    std::pmr::vector<GeometryUpload>& uploads,
    std::optional<GeometryRelocation>& relocation,
    uint64_t& uploadBytes) {
    for (auto& wire : mesh.Wireframes) {
        if (wire.Mask == mask) return &wire;
    }
    uint32_t count = 0;
    for (size_t i = 0; i < mesh.Layout.Ranges.size(); ++i) {
        if (mask & (1u << i)) count += mesh.Layout.Ranges[i].Count;
    }
    auto alloc = pool.Allocate(count, relocation);
    if (!alloc) {
        RADRAY_ERR_LOG("Cannot allocate terrain wireframe indices");
        return nullptr;
    }
    if (relocation) {
        frameSlot.Emplace<radray::IntrusivePtr<radray::GpuBuffer>>(relocation->Source);
        if (relocation->CopyBytes) {
            uploads.push_back({
                .Target = relocation->Destination,
                .CopySource = relocation->Source,
                .CopyBytes = relocation->CopyBytes,
            });
        }
    }
    radray::vector<radray::byte> bytes(alloc->GetByteSize());
    if (!WriteWireframeIndices(bytes, mesh.Layout, mask)) return nullptr;
    uploadBytes += bytes.size();
    uploads.push_back({alloc->GetGpuBuffer(), alloc->GetByteOffset(), radray::RDGUploadSource::OwnedBytes(std::move(bytes))});
    return &mesh.Wireframes.emplace_back(TerrainWireframe{mask, std::move(*alloc)});
}

struct TerrainMeshWrite {
    uint8_t PoolTag{};
    uint32_t PageId{};
    radray::IntrusivePtr<radray::GpuBuffer> Buffer;
    uint64_t Offset{};
    std::span<const radray::byte> Bytes;
};

void PackTerrainMeshWrites(std::span<TerrainMeshWrite> writes, SlotUploads slot) {
    // Every upload targets a newly allocated range. Replaced ranges remain owned by the frame slot.
    std::ranges::sort(writes, std::less<>{}, [](const TerrainMeshWrite& write) { return write.Buffer.Get(); });
    while (!writes.empty()) {
        const auto& first = writes.front();
        size_t count = 1;
        size_t bytes = first.Bytes.size();
        constexpr size_t kMaxPackedBytes = 8u << 20;
        while (count < writes.size() && bytes <= kMaxPackedBytes &&
               writes[count].Bytes.size() <= kMaxPackedBytes - bytes) {
            bytes += writes[count++].Bytes.size();
        }
        if (count == 1) {
            slot.Geometry.push_back({first.Buffer, first.Offset, radray::RDGUploadSource::BorrowedBytes(first.Bytes)});
        } else {
            struct PackedWrites {
                radray::vector<radray::gpu::BufferRange> Ranges;
                radray::vector<std::span<const radray::byte>> Sources;
                radray::vector<GeometryCopyDestination> Destinations;
            };
            auto& packed = *slot.Frame.Emplace<PackedWrites>();
            packed.Ranges.reserve(count);
            packed.Sources.reserve(count);
            for (size_t start = 0; start < count;) {
                const auto& target = writes[start].Buffer;
                size_t end = start;
                do {
                    const auto& write = writes[end++];
                    packed.Ranges.push_back({write.Offset, write.Bytes.size()});
                    packed.Sources.push_back(write.Bytes);
                } while (end < count && writes[end].Buffer == target);
                packed.Destinations.push_back({target, std::span(packed.Ranges).subspan(start, end - start)});
                start = end;
            }
            using Parts = std::span<const std::span<const radray::byte>>;
            auto source = radray::RDGUploadSource::Generated(bytes, Parts{packed.Sources}, +[](const Parts& pieces, radray::RDGUploadWriteContext& ctx) noexcept {
                    auto* destination = ctx.Bytes.data();
                    for (const auto& piece : pieces) {
                        std::memcpy(destination, piece.data(), piece.size());
                        destination += piece.size();
                    }
                    return true; });
            slot.Geometry.push_back({{}, 0, std::move(source), packed.Destinations});
        }
        writes = writes.subspan(count);
    }
}
}  // namespace

void TerrainEyeCrossingCache::IncludePlane(uint32_t axis, double delta) noexcept {
    // Keep a conservative margin when camera and mesh origins have very different magnitudes.
    constexpr double kMargin = 1e-5;
    if (delta <= kMargin) Lower[axis] = std::max(Lower[axis], std::min(0.0, delta + kMargin));
    if (delta >= -kMargin) Upper[axis] = std::min(Upper[axis], std::max(0.0, delta - kMargin));
}

namespace {
struct FaceMask {
    uint32_t Bits{};
    bool MayCross{};
};

template <bool TrackPlanes>
FaceMask EvaluateFaces(
    const TerrainHotSlot& hot,
    const radray::array<int32_t, 3>& block,
    const radray::array<double, 3>& eye,
    bool valid,
    std::span<const luciora_gpu_instance> instances,
    uint32_t requested,
    TerrainEyeCrossingCache* cache) noexcept {
    if (hot.Layer == LUCIORA_GPU_MATERIAL_TRANSLUCENT || !(hot.Flags & kTerrainHotFlagFiniteBounds) || !valid) {
        return {requested, false};
    }
    FaceMask result{hot.GroupBits[6] & requested, false};
    if (result.Bits == requested) return result;
    const bool standard = hot.SectionBoundsAxes == 7 && instances.size() == 1 &&
                          std::abs(eye[0]) <= 1.5 && std::abs(eye[1]) <= 1.5 && std::abs(eye[2]) <= 1.5;
    for (const auto& instance : instances) {
        for (uint32_t a = 0; a < 3; ++a) {
            const uint32_t positive = hot.GroupBits[2 * a] & requested;
            const uint32_t negative = hot.GroupBits[2 * a + 1] & requested;
            if (!(positive | negative)) continue;
            const int64_t diff = int64_t(block[a]) - instance.origin[a];
            if (standard) {
                if (diff <= -4) {
                    result.Bits |= negative;
                    continue;
                }
                if (diff >= 20) {
                    result.Bits |= positive;
                    continue;
                }
            }
            const double position = double(diff) + eye[a];
            if (!std::isfinite(position)) return {requested, false};
            // For bounds inside a section, neither plane can cross the one-block eye box at this distance.
            if (hot.SectionBoundsAxes & (1u << a)) {
                if (position < -2) {
                    result.Bits |= negative;
                    continue;
                }
                if (position > 18) {
                    result.Bits |= positive;
                    continue;
                }
            }
            if (positive) {
                const double plane = (double(hot.MinBound[a]) - 0.001) - position;
                if (plane <= 0) result.Bits |= positive;
                if constexpr (TrackPlanes) {
                    if (std::abs(plane) <= 1.00001) {
                        cache->IncludePlane(a, plane);
                        result.MayCross = true;
                    }
                }
            }
            if (negative) {
                const double plane = (double(hot.MaxBound[a]) + 0.001) - position;
                if (plane >= 0) result.Bits |= negative;
                if constexpr (TrackPlanes) {
                    if (std::abs(plane) <= 1.00001) {
                        cache->IncludePlane(a, plane);
                        result.MayCross = true;
                    }
                }
            }
        }
        if (result.Bits == requested) break;
    }
    return result;
}
ProjectedTerrainBounds ProjectTerrainBoundsWithViewProj(
    const TerrainHotSlot& hot,
    const luciora_gpu_instance& instance,
    const luciora_gpu_terrain_view_desc& frame,
    const Eigen::Matrix4f& viewProj) noexcept {
    if (!(hot.Flags & kTerrainHotFlagFiniteBounds)) return {};
    const float inf = std::numeric_limits<float>::infinity();
    ProjectedTerrainBounds bounds{inf, -inf, inf, -inf, true};
    for (unsigned corner = 0; corner < 8; ++corner) {
        Eigen::Vector4f position;
        for (unsigned axis = 0; axis < 3; ++axis) {
            const int64_t delta = int64_t(instance.origin[axis]) - frame.camera_block[axis];
            if (delta < INT32_MIN || delta > INT32_MAX) return {};
            position[axis] = ((corner & (1u << axis) ? hot.MaxBound[axis] : hot.MinBound[axis]) + float(delta)) - frame.camera_fraction[axis];
        }
        position.w() = 1;
        const Eigen::Vector4f clip = viewProj * position;
        if (!clip.allFinite() || clip.w() <= 0.001f) return {};
        const float x = clip.x() / clip.w();
        const float y = clip.y() / clip.w();
        if (!std::isfinite(x) || !std::isfinite(y)) return {};
        constexpr float kMargin = 0.001f;
        bounds.Left = std::min(bounds.Left, x - kMargin);
        bounds.Right = std::max(bounds.Right, x + kMargin);
        bounds.Bottom = std::min(bounds.Bottom, y - kMargin);
        bounds.Top = std::max(bounds.Top, y + kMargin);
    }
    return bounds;
}

bool MatchesClassicCamera(const TerrainViewCacheSlot::Layer& layer, const luciora_gpu_terrain_view_desc& f) noexcept {
    // Cache identity includes the exact floating-point camera inputs used to sort translucent geometry.
    const auto sameBits = [](const auto& cached, const auto& current) {
        return std::ranges::equal(std::as_bytes(std::span{cached}), std::as_bytes(std::span{current}));
    };
    return layer.ClassicCameraBlock[0] == f.camera_block[0] &&
           layer.ClassicCameraBlock[1] == f.camera_block[1] &&
           layer.ClassicCameraBlock[2] == f.camera_block[2] &&
           sameBits(layer.ClassicCameraFraction, f.camera_fraction) &&
           sameBits(layer.ClassicView, f.view) &&
           sameBits(layer.ClassicProjection, f.projection);
}
}  // namespace

uint32_t ComputeHotSlotVisibleMask(
    const TerrainHotSlot& hot,
    const radray::array<int32_t, 3>& block,
    const radray::array<double, 3>& eye,
    bool valid,
    std::span<const luciora_gpu_instance> instances,
    uint32_t requested) noexcept {
    return EvaluateFaces<false>(hot, block, eye, valid, instances, hot.FullMask & requested, nullptr).Bits;
}

uint32_t TerrainEyeCrossingCache::Capture(
    const luciora_gpu_visible_item& item,
    const TerrainHotSlot& hot,
    std::span<const luciora_gpu_instance> instances) {
    const auto requested = uint8_t(item.element_mask & hot.ValidMask);
    const auto result = EvaluateFaces<true>(hot, BaseBlock, Center, EyeValid, instances, requested, this);
    if (result.MayCross) {
        CrossingItems.push_back({uint32_t(item.mesh), item.first_instance, item.instance_count, requested, uint8_t(result.Bits)});
    }
    return result.Bits;
}

bool AreProjectedBoundsDisjoint(const ProjectedTerrainBounds& a, const ProjectedTerrainBounds& b) noexcept {
    return a.Valid && b.Valid && (a.Right < b.Left || b.Right < a.Left || a.Top < b.Bottom || b.Top < a.Bottom);
}

ProjectedTerrainBounds ProjectTerrainBounds(
    const TerrainHotSlot& hot,
    const luciora_gpu_instance& instance,
    const luciora_gpu_terrain_view_desc& frame) noexcept {
    const auto view = Eigen::Map<const Eigen::Matrix4f>(frame.view);
    const auto projection = Eigen::Map<const Eigen::Matrix4f>(frame.projection);
    const Eigen::Matrix4f viewProj = projection * view;
    return ProjectTerrainBoundsWithViewProj(hot, instance, frame, viewProj);
}

bool TerrainResidency::GroupDisjointClassicItems(std::span<const luciora_gpu_instance> instances, const luciora_gpu_terrain_view_desc& frame) {
    auto& items = _fastClassicTranslucent;
    if (items.size() < 3 || (_translucentVertices->GetPageCount() < 2 && _indices->GetPageCount() < 2)) return false;
    const auto samePage = [](const auto& a, const auto& b) { return a.VertexPageId == b.VertexPageId && a.IndexPageId == b.IndexPageId; };
    const Eigen::Matrix4f viewProj = Eigen::Map<const Eigen::Matrix4f>(frame.projection) * Eigen::Map<const Eigen::Matrix4f>(frame.view);
    _classicBounds.resize(items.size());
    _classicBoundsState.assign(items.size(), 0u);
    const auto getBounds = [&](size_t idx) -> const ProjectedTerrainBounds& {
        if (!_classicBoundsState[idx]) {
            const auto& item = items[idx];
            _classicBounds[idx] = item.Arg.InstanceCount == 1
                                      ? ProjectTerrainBoundsWithViewProj(_hotSlots[item.SlotId], instances[item.Arg.FirstInstance], frame, viewProj)
                                      : ProjectedTerrainBounds{};
            _classicBoundsState[idx] = 1u;
        }
        return _classicBounds[idx];
    };
    bool reordered = false;
    for (size_t i = 1; i + 1 < items.size(); ++i) {
        if (samePage(items[i - 1], items[i])) continue;
        const size_t limit = std::min(items.size(), i + 8);
        for (size_t j = i + 1; j < limit; ++j) {
            if (!samePage(items[i - 1], items[j])) continue;
            const auto& candidateBounds = getBounds(j);
            bool disjoint = true;
            for (size_t k = i; k < j; ++k) {
                if (!AreProjectedBoundsDisjoint(candidateBounds, getBounds(k))) {
                    disjoint = false;
                    break;
                }
            }
            if (!disjoint) break;
            std::rotate(items.begin() + i, items.begin() + j, items.begin() + j + 1);
            std::rotate(_classicBounds.begin() + i, _classicBounds.begin() + j, _classicBounds.begin() + j + 1);
            std::rotate(_classicBoundsState.begin() + i, _classicBoundsState.begin() + j, _classicBoundsState.begin() + j + 1);
            reordered = true;
            break;
        }
    }
    return reordered;
}

void TerrainEyeCrossingCache::Reset(const radray::array<int32_t, 3>& block, const radray::array<double, 3>& eye, bool valid) noexcept {
    BaseBlock = block;
    Center = eye;
    EyeValid = valid;
    CrossingItems.clear();
    Lower.fill(-1);
    Upper.fill(1);
    LastDelta = {};
}

bool TerrainEyeCrossingCache::Matches(
    const radray::array<int32_t, 3>& block,
    const radray::array<double, 3>& eye,
    bool valid,
    std::span<const TerrainHotSlot> slots,
    std::span<const luciora_gpu_instance> instances) noexcept {
    if (valid != EyeValid) return false;
    if (!valid || (block == BaseBlock && eye == Center)) return true;
    radray::array<double, 3> delta;
    bool insidePlanes = true;
    for (size_t a = 0; a < 3; ++a) {
        delta[a] = double(int64_t(block[a]) - BaseBlock[a]) + eye[a] - Center[a];
        if (!(std::abs(delta[a]) < 1.0)) return false;
        if (delta[a] != 0 && !(delta[a] > Lower[a] && delta[a] < Upper[a])) insidePlanes = false;
    }
    if (insidePlanes || LastDelta == delta) return true;
    for (const auto& item : CrossingItems) {
        const auto mask = ComputeHotSlotVisibleMask(
            slots[item.Mesh], block, eye, true, instances.subspan(item.FirstInstance, item.InstanceCount), item.RequestedMask);
        if (mask != item.EffectiveMask) return false;
    }
    LastDelta = delta;
    return true;
}

void EmitHotSlotSolidIndirectArgs(
    const TerrainHotSlot& hot,
    const TerrainMeshLayout* wideFallbackLayout,
    uint32_t quadBaseFirstIndex,
    uint32_t mask,
    uint32_t firstInstance,
    uint32_t instanceCount,
    radray::vector<radray::gpu::DrawIndexedIndirectArguments>& outArgs) {
    mask &= hot.ValidMask;
    if (!mask || !instanceCount) return;
    if (instanceCount == 1 && mask == hot.ValidMask) {
        outArgs.push_back({hot.IndexCount, 1, quadBaseFirstIndex, int32_t(hot.FirstVertex), firstInstance});
        return;
    }
    const bool wide = (hot.Flags & kTerrainHotFlagWideCounts) != 0;
    if (wide && !wideFallbackLayout) return;
    const auto endIndex = [&](uint32_t range) {
        if (wide) {
            const auto& r = wideFallbackLayout->Ranges[range];
            return r.First + r.Count;
        }
        return range == 6 ? hot.IndexCount : uint32_t(hot.RangeEndQuads[range]) * 6;
    };
    while (mask) {
        const uint32_t first = std::countr_zero(mask);
        const uint32_t count = instanceCount == 1 ? std::countr_one(mask >> first) : 1;
        const uint32_t begin = first ? endIndex(first - 1) : 0;
        outArgs.push_back({endIndex(first + count - 1) - begin, instanceCount, quadBaseFirstIndex + begin, int32_t(hot.FirstVertex), firstInstance});
        mask &= ~(((1u << count) - 1) << first);
    }
}

QuadIndexBinding::operator bool() const noexcept {
    return Buffer != nullptr && IndexCount != 0u && IndexStride != 0u;
}

radray::gpu::IndexBufferView QuadIndexBinding::GetIndexBufferView() const noexcept {
    if (!Buffer) return {};
    return {Buffer->GetBuffer(), 0u, IndexStride};
}

uint64_t QuadIndexBinding::GetByteSize() const noexcept {
    return uint64_t{IndexCount} * IndexStride;
}

void TerrainLayerDrawData::Clear() noexcept {
    Batches.clear();
    IndexedArguments.clear();
    IndirectSize = 0;
    RecordCount = 0;
    SelectedGroups = 0;
    OcclusionExtent = 8.f;
    Intrinsic = true;
}

void TerrainViewDrawData::Clear() noexcept {
    for (auto& layer : Layers) layer.Clear();
    Oit = false;
    Wireframe = false;
    CompatLayers = 0;
    HasAnyDraws = false;
    TotalIndirectArguments = 0;
}

bool TerrainViewCacheSlot::MatchesVisible(const luciora_gpu_terrain_view_desc& view) const noexcept {
    return Epoch == view.epoch && view.visible_version && VisibleVersion == view.visible_version && Visible.size() == view.visible_count;
}

bool TerrainViewCacheSlot::MatchesOrigins(const luciora_gpu_terrain_view_desc& view) const noexcept {
    return Epoch == view.epoch && view.origins_version && OriginsVersion == view.origins_version && Instances.size() == view.instance_count;
}

bool TerrainViewCacheSlot::MatchesInstances(const luciora_gpu_terrain_view_desc& view) const noexcept {
    return Epoch == view.epoch && view.instances_version && InstancesVersion == view.instances_version && Instances.size() == view.instance_count;
}

namespace {
std::pair<uint32_t, uint32_t> ResolvePoolCapacities(
    uint32_t init,
    uint32_t max,
    uint32_t defaultInit,
    uint32_t defaultMax) noexcept {
    if (!init && !max) return {defaultInit, defaultMax};
    const uint32_t resolvedInit = init ? init : defaultInit;
    const uint32_t resolvedMax = max ? max : resolvedInit;
    return {resolvedInit, resolvedMax};
}

uint32_t DefaultElementsForMiB(const radray::gpu::Device& device, uint64_t mib, uint32_t stride) noexcept {
    const auto limit = device.GetCapabilities().Limits.MaxBufferSize;
    const uint64_t maxBytes = limit ? limit : uint64_t{std::numeric_limits<uint32_t>::max()};
    return static_cast<uint32_t>(std::min<uint64_t>(mib << 20, maxBytes) / stride);
}
}  // namespace

bool TerrainResidency::Create(
    radray::DeviceContext& device,
    radray::unique_ptr<TerrainResidency>& out,
    const TerrainPoolConfig& config) {
    if (out) RADRAY_ABORT("TerrainResidency output occupied");
    auto& gpuDevice = device.GetDevice();
    const auto [solidInit, solidMax] = ResolvePoolCapacities(
        config.SolidVertexPageCapacity,
        config.SolidVertexMaxPageCapacity,
        DefaultElementsForMiB(gpuDevice, 32, 28),
        DefaultElementsForMiB(gpuDevice, 64, 28));
    const auto [transVInit, transVMax] = ResolvePoolCapacities(
        config.TranslucentVertexPageCapacity,
        config.TranslucentVertexMaxPageCapacity,
        DefaultElementsForMiB(gpuDevice, 16, 28),
        DefaultElementsForMiB(gpuDevice, 512, 28));
    const auto [transIInit, transIMax] = ResolvePoolCapacities(
        config.TranslucentIndexPageCapacity,
        config.TranslucentIndexMaxPageCapacity,
        DefaultElementsForMiB(gpuDevice, 8, 4),
        DefaultElementsForMiB(gpuDevice, 128, 4));
    radray::unique_ptr<PagedGeometryPool> vertices;
    radray::unique_ptr<ElasticGeometryPool> translucentVertices;
    radray::unique_ptr<ElasticGeometryPool> indices;
    if (!PagedGeometryPool::Create(
            gpuDevice,
            {
                .Stride = 28u,
                .InitialPageCapacity = solidInit,
                .MaxPageCapacity = solidMax,
                .Usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopySource,
                .DebugNamePrefix = "TerrainVertices",
            },
            vertices) ||
        !ElasticGeometryPool::Create(
            gpuDevice,
            {
                .Stride = 28u,
                .InitialPageCapacity = transVInit,
                .MaxPageCapacity = transVMax,
                .Usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopySource,
                .DebugNamePrefix = "TranslucentVertices",
            },
            translucentVertices) ||
        !ElasticGeometryPool::Create(
            gpuDevice,
            {
                .Stride = 4u,
                .InitialPageCapacity = transIInit,
                .MaxPageCapacity = transIMax,
                .Usage = radray::gpu::BufferUse::Index | radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopySource,
                .DebugNamePrefix = "TranslucentIndices",
            },
            indices)) {
        return false;
    }
    out = radray::unique_ptr<TerrainResidency>(new TerrainResidency(
        device,
        config,
        std::move(vertices),
        std::move(translucentVertices),
        std::move(indices)));
    return true;
}

TerrainResidency::TerrainResidency(
    radray::DeviceContext& device,
    const TerrainPoolConfig& config,
    radray::unique_ptr<PagedGeometryPool> vertices,
    radray::unique_ptr<ElasticGeometryPool> translucentVertices,
    radray::unique_ptr<ElasticGeometryPool> indices)
    : _device(device),
      _config(config),
      _vertices(std::move(vertices)),
      _translucentVertices(std::move(translucentVertices)),
      _indices(std::move(indices)) {
    _state.MeshesBySlot.reserve(4096);
    _hotSlots.reserve(4096);
    _fastClassicTranslucent.reserve(1024);
}

TerrainViewCacheSlot& TerrainResidency::View(size_t index) {
    return *_views[index];
}

QuadIndexBinding TerrainResidency::QuadIndices() const noexcept {
    if (_quadBuffer32) {
        return {_quadBuffer32, 0u, _quadIndexCount32, 4u};
    }
    if (_quadIndices16) {
        return {_quadIndices16.GetGpuBuffer(), _quadIndices16.GetFirstElement(), _quadIndices16.GetElementCount(), 2u};
    }
    return {};
}

TerrainResidency::RetiredTerrainAllocations& TerrainResidency::Retired(radray::FrameSlot& slot) {
    if (!_retired) _retired = slot.Emplace<RetiredTerrainAllocations>();
    return *_retired;
}

bool TerrainResidency::EvacuateSparseVertexPage(PagedGeometryPool& pool, uint32_t stride, SlotUploads slot) {
    // Every interval in the source page must belong to the live meshes in this plan. In-flight ranges defer evacuation.
    if (pool.GetPageCount() < 2) return false;
    uint32_t source = UINT32_MAX, used = (256u << 10) / stride + 1;
    for (uint32_t page = 0; page < pool.GetPageSlots(); ++page) {
        const uint32_t live = pool.GetPageUsedElements(page);
        if (live && live < used && live <= pool.GetPageCapacityElements(page) / 8) {
            used = live;
            source = page;
        }
    }
    if (source == UINT32_MAX) return false;
    const auto destination = pool.FindMostFilledPage(used, source);
    if (!destination || *destination > (UINT16_MAX - 2) / 3 || !pool.GetPageUsedElements(*destination)) return false;
    radray::InlineVector<uint32_t, 8> slots;
    uint32_t owned = 0;
    for (uint32_t id = 1; id < _state.MeshesBySlot.size(); ++id) {
        const auto& mesh = _state.MeshesBySlot[id];
        if (!mesh.Active || (stride != 16 && mesh.Layout.Layer == LUCIORA_GPU_MATERIAL_TRANSLUCENT) || mesh.Geometry.GetStride() != stride ||
            mesh.Geometry.GetPageIndex() != source) continue;
        if (slots.size() == 8) return false;
        slots.push_back(id);
        owned += mesh.Geometry.GetElementCount();
    }
    if (owned != used) return false;
    radray::InlineVector<GeometryAllocation, 8> replacements;
    for (uint32_t id : slots) {
        auto allocation = pool.TryAllocateInPage(*destination, _state.MeshesBySlot[id].Geometry.GetElementCount());
        if (!allocation) return false;
        replacements.push_back(std::move(*allocation));
    }
    for (size_t i = 0; i < slots.size(); ++i) {
        auto& mesh = _state.MeshesBySlot[slots[i]];
        auto& target = replacements[i];
        slot.Geometry.push_back({.Target = target.GetGpuBuffer(), .Offset = target.GetByteOffset(), .CopySource = mesh.Geometry.GetGpuBuffer(), .CopyBytes = mesh.Geometry.GetByteSize(), .CopySourceOffset = mesh.Geometry.GetByteOffset()});
        Retired(slot.Frame).Vertices.push_back(std::move(mesh.Geometry));
        mesh.Geometry = std::move(target);
        mesh.VertexPageId = *destination * 3 + (stride == 16 ? 2u : uint32_t(stride == 24));
        ++_layerGeometryVersion[mesh.Layout.Layer];
        // The destination page and vertex range were validated by the same pool at allocation.
        if (!ValidateAndSyncHotSlot(slots[i])) AbortUnexpectedException("Terrain page evacuation hot slot");
    }
    _evacuatedBytes += uint64_t(used) * stride;
    return true;
}

bool TerrainResidency::AppendFilteredCutout(TerrainMesh& mesh, const luciora_gpu_visible_item& item, const luciora_gpu_instance& instance,
                                            const radray::array<int32_t, 3>& cameraBlock, const radray::array<double, 3>& eye, SlotUploads slot,
                                            radray::vector<radray::gpu::DrawIndexedIndirectArguments>& args, uint64_t& uploadBytes) {
    uint8_t directions = 1u << 6;
    // A cached draw may survive less than one block of eye translation on each axis.
    for (uint32_t a = 0; a < 3; ++a) {
        const double position = double(int64_t(cameraBlock[a]) - instance.origin[a]) + eye[a];
        if (position >= mesh.Layout.Minimum[a] - 1.002) directions |= uint8_t(1u << (2 * a));
        if (position <= mesh.Layout.Maximum[a] + 1.002) directions |= uint8_t(2u << (2 * a));
    }
    if (mesh.Indices && mesh.FilterDirections != directions) {
        _filteredIndicesBytes -= mesh.Indices.GetByteSize();
        Retired(slot.Frame).Indices.push_back(std::move(mesh.Indices));
        ++_layerGeometryVersion[Cutout];
    }
    if (!mesh.Indices) {
        const uint32_t count = CutoutIndexCount(mesh.Layout, directions);
        if (!count) return false;
        // Amortize uploads only for meshes that lose at least a quarter of their indices.
        if (count > mesh.Layout.VertexCount * 9 / 8 || count * 2 > _cutoutWriteBudget) return false;
        auto selected = _compactQuadPool->TryAllocateInPage(_quadIndices16.GetPageIndex(), count);
        if (!selected) return false;
        radray::vector<radray::byte> bytes(selected->GetByteSize());
        if (!WriteCutoutIndices(bytes, mesh.Layout, directions)) return false;
        _cutoutWriteBudget -= uint32_t(bytes.size());
        uploadBytes += bytes.size();
        _filteredIndicesBytes += bytes.size();
        slot.Geometry.push_back({selected->GetGpuBuffer(), selected->GetByteOffset(), radray::RDGUploadSource::OwnedBytes(std::move(bytes))});
        mesh.FilterDirections = directions;
        mesh.Indices = std::move(*selected);
    }
    args.push_back({mesh.Indices.GetElementCount(), 1, mesh.Indices.GetFirstElement(), mesh.Geometry.GetStride() == 16 ? 0 : int32_t(mesh.Geometry.GetFirstElement()), item.first_instance});
    return true;
}

void TerrainResidency::RetireMesh(TerrainMesh& mesh, radray::FrameSlot& slot) {
    if (mesh.Layout.Layer == LUCIORA_GPU_MATERIAL_CUTOUT) {
        _cutoutVertexBytes -= mesh.Geometry.GetByteSize();
        if (mesh.Geometry.GetStride() == 24) _compactCutoutBytes -= mesh.Geometry.GetByteSize();
        if (mesh.Indices) _filteredIndicesBytes -= mesh.Indices.GetByteSize();
    }
    auto& retired = Retired(slot);
    if (mesh.Geometry) retired.Vertices.push_back(std::move(mesh.Geometry));
    if (mesh.Indices) retired.Indices.push_back(std::move(mesh.Indices));
    for (auto& wire : mesh.Wireframes) retired.Indices.push_back(std::move(wire.Indices));
    mesh = {};
}

void TerrainResidency::BeginSlotViews(std::span<const luciora_gpu_terrain_view_desc> views, radray::FrameSlot& slot) {
    _retired = nullptr;
    _cutoutWriteBudget = 256u << 10;
    if (!views.empty()) {
        const bool wireframe = std::any_of(views.begin(), views.end(), [](const auto& view) { return (view.flags & LUCIORA_GPU_FRAME_WIREFRAME) != 0; });
        if (_state.WireframeActive && !wireframe) {
            ++_layerGeometryVersion[0];
            ++_layerGeometryVersion[1];
            for (auto& mesh : _state.MeshesBySlot) {
                if (!mesh.Active || mesh.Wireframes.empty()) continue;
                for (auto& wire : mesh.Wireframes) {
                    Retired(slot).Indices.push_back(std::move(wire.Indices));
                }
                mesh.Wireframes.clear();
            }
        }
        _state.WireframeActive = wireframe;
        _views.resize(views.size());
        for (auto& view : _views) {
            if (!view) view = radray::make_unique<TerrainViewCacheSlot>();
        }
    }
#ifdef RADRAY_ENABLE_PROFILER
    luciora_gpu_frame_metrics beforeTrim{};
    MeasureGeometry(beforeTrim);
#endif
    if (_retireQuadSpace && !_state.ResidentMeshCount && views.empty() && (_quadBuffer32 || _quadIndices16)) {
        if (_quadBuffer32) {
            Retired(slot).Buffers.push_back(std::move(_quadBuffer32));
            _quadIndexCount32 = 0;
            _quadVertexCapacity = 0;
            _retireQuadSpace = false;
        } else if (_compactQuadPool->GetAllocatedBytes() == _quadIndices16.GetByteSize()) {
            if (_compactQuadPool->GetCapacityBytes() > _quadIndices16.GetByteSize()) {
                // A static menu draw can acquire a fresh prefix while old commands still reference this pool.
                struct RetiredQuadPool {
                    radray::unique_ptr<ElasticGeometryPool> Pool;
                    GeometryAllocation Prefix;
                };
                slot.Emplace<RetiredQuadPool>(std::move(_compactQuadPool), std::move(_quadIndices16));
                _quadVertexCapacity = 0;
            }
            _retireQuadSpace = false;
        }
    }
    if (_compactQuadPool) _compactQuadPool->TrimEmptyPages();
    // Retired allocations from two frames ago were released during FrameScheduler::BeginFrame.
    if (_vertices && (_vertices->GetPageCount() > 1 || (_state.ResidentMeshCount == 0 && _vertices->GetPageCount() > 0))) {
        _vertices->TrimEmptyPages();
    }
    if (_translucentVertices && (_translucentVertices->GetPageCount() > 1 || (_state.ResidentMeshCount == 0 && _translucentVertices->GetPageCount() > 0))) {
        _translucentVertices->TrimEmptyPages();
    }
    _indices->TrimEmptyPages();
    if (_narrowIndices) _narrowIndices->TrimEmptyPages();
    if (_compactVertices) _compactVertices->TrimEmptyPages();
    if (_packedVertices) _packedVertices->TrimEmptyPages();
#ifdef RADRAY_ENABLE_PROFILER
    luciora_gpu_frame_metrics afterTrim{};
    MeasureGeometry(afterTrim);
    RADRAY_PROFILE_PLOT("Luciora.Geometry.PoolVertexCapacity", double(afterTrim.vertex_capacity));
    RADRAY_PROFILE_PLOT("Luciora.Geometry.PoolIndexCapacity", double(afterTrim.index_capacity));
    uint64_t instanceCapacity = 0;
    for (const auto& view : _views) {
        if (view && view->InstancePool) instanceCapacity += view->InstancePool->GetDesc().Size;
    }
    RADRAY_PROFILE_PLOT("Luciora.Geometry.InstancePoolCapacity", double(instanceCapacity));
    RADRAY_PROFILE_PLOT("Luciora.Geometry.TrimmedPageBytes", double(beforeTrim.vertex_capacity + beforeTrim.index_capacity -
                                                                    afterTrim.vertex_capacity - afterTrim.index_capacity));
#endif
}

bool SlotPromotedBuffer::Prepare(
    radray::gpu::Device& device,
    bool unchanged,
    uint64_t bytes,
    radray::gpu::BufferUses usage,
    radray::IntrusivePtr<radray::GpuBuffer>& output,
    bool& upload,
    bool hasDraws) {
    constexpr uint64_t kMinCapacity = 4096;
    uint32_t nextStable = 0;
    if (bytes && unchanged && bytes == LastBytes) {
        nextStable = StableFrames;
        if (hasDraws && nextStable < 2) ++nextStable;
    }
    const bool persistent = hasDraws && nextStable == 2;
    const uint64_t capacity = Buffer ? Buffer->GetDesc().Size : 0;
    const bool grow = persistent && bytes > capacity;
    const bool needUpload = persistent && (StableFrames < 2 || grow);
#ifdef RADRAY_ENABLE_PROFILER
    static uint64_t grownBytes = 0;
    if (persistent && Buffer && !grow) {
        static uint64_t reused = 0;
        RADRAY_PROFILE_PLOT("Luciora.Terrain.PromotedBuffer.Reuses", double(++reused));
    }
#endif
    if (grow) {
        const uint64_t deviceLimit = device.GetCapabilities().Limits.MaxBufferSize;
        const uint64_t limit = deviceLimit ? deviceLimit : std::numeric_limits<uint64_t>::max();
        if (bytes > limit) {
            RADRAY_ERR_LOG("Terrain buffer of {} bytes exceeds device limit {}", bytes, limit);
            return false;
        }
        const uint64_t desired = std::max(bytes, kMinCapacity);
        const uint64_t newCapacity = desired > std::bit_floor(limit) ? limit : std::bit_ceil(desired);
        auto created = radray::GpuBuffer::Create(device, {.Size = newCapacity, .Usage = usage | radray::gpu::BufferUse::CopyDestination});
        if (!created) {
            RADRAY_ERR_LOG("Cannot promote terrain buffer to {} bytes", newCapacity);
            return false;
        }
#ifdef RADRAY_ENABLE_PROFILER
        static uint64_t grows = 0;
        static uint64_t allocatedBytes = 0;
        RADRAY_PROFILE_PLOT("Luciora.Terrain.PromotedBuffer.Grows", double(++grows));
        allocatedBytes += newCapacity;
        RADRAY_PROFILE_PLOT("Luciora.Terrain.PromotedBuffer.AllocatedBytes", double(allocatedBytes));
        grownBytes += newCapacity - capacity;
        RADRAY_PROFILE_PLOT("Luciora.Terrain.PromotedBuffer.GrownBytes", double(grownBytes));
#endif
        Buffer = created.Release();
    } else if (!bytes || (capacity > kMinCapacity && bytes < capacity / 4)) {
#ifdef RADRAY_ENABLE_PROFILER
        if (Buffer) {
            static uint64_t releases = 0;
            static uint64_t releasedBytes = 0;
            RADRAY_PROFILE_PLOT("Luciora.Terrain.PromotedBuffer.Releases", double(++releases));
            releasedBytes += capacity;
            RADRAY_PROFILE_PLOT("Luciora.Terrain.PromotedBuffer.ReleasedBytes", double(releasedBytes));
        }
#endif
        Buffer = {};
    }
    LastBytes = bytes;
    StableFrames = nextStable;
    output = persistent ? Buffer : nullptr;
    upload = needUpload;
#ifdef RADRAY_ENABLE_PROFILER
    if (needUpload) {
        static uint64_t uploads = 0;
        static uint64_t uploadedBytes = 0;
        RADRAY_PROFILE_PLOT("Luciora.Terrain.PromotedBuffer.Uploads", double(++uploads));
        uploadedBytes += bytes;
        RADRAY_PROFILE_PLOT("Luciora.Terrain.PromotedBuffer.UploadBytes", double(uploadedBytes));
    }
#endif
    return true;
}

bool TerrainResidency::EnsureQuadIndices(
    uint32_t vertexCount,
    std::pmr::vector<GeometryUpload>& uploads,
    radray::FrameSlot* retireSlot,
    uint64_t* uploadBytesOut,
    bool* grewOut) {
    if (grewOut) *grewOut = false;
    if (vertexCount <= _quadVertexCapacity) return true;
    uint32_t capacity = 65536;
    while (capacity < vertexCount) {
        if (capacity > UINT32_MAX / 2) {
            RADRAY_ERR_LOG("Shared quad index capacity overflow");
            return false;
        }
        capacity *= 2;
    }
    const uint32_t indexCount = capacity / 4u * 6u;
    // Each draw uses a base vertex. Only the largest individual mesh determines the index width.
    const bool compact = capacity <= uint32_t{UINT16_MAX} + 1u;
    if (compact) {
        if (!_compactQuadPool) {
            const uint32_t maxCompactCap = _config.CompactQuadMaxIndexCapacity ? _config.CompactQuadMaxIndexCapacity : (4u << 20);
            if (!ElasticGeometryPool::Create(
                    _device.GetDevice(),
                    {
                        .Stride = 2u,
                        .InitialPageCapacity = indexCount,
                        .MaxPageCapacity = std::max(indexCount, maxCompactCap),
                        .Usage = radray::gpu::BufferUse::Index | radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopySource,
                        .DebugNamePrefix = "QuadIndices16",
                    },
                    _compactQuadPool)) {
                return false;
            }
        }
        std::optional<GeometryRelocation> quadReloc;
        auto allocation = _compactQuadPool->Allocate(indexCount, quadReloc);
        if (!allocation) {
            RADRAY_ERR_LOG("Cannot allocate shared 16-bit quad indices");
            return false;
        }
        if (quadReloc && retireSlot) {
            retireSlot->Emplace<radray::IntrusivePtr<radray::GpuBuffer>>(std::move(quadReloc->Source));
        }
        auto& owner = *allocation;
        if (uploadBytesOut) *uploadBytesOut += owner.GetByteSize();
        uploads.push_back({
            owner.GetGpuBuffer(),
            owner.GetByteOffset(),
            radray::RDGUploadSource::Generated(
                owner.GetByteSize(),
                radray::array<uint32_t, 2>{capacity, 2u},
                +[](const radray::array<uint32_t, 2>& layout, radray::RDGUploadWriteContext& context) noexcept {
                    return WriteQuadIndices(context.Bytes, layout[0], layout[1]);
                }),
        });
        if (_quadIndices16 && retireSlot) Retired(*retireSlot).Indices.push_back(std::move(_quadIndices16));
        if (_quadBuffer32 && retireSlot) Retired(*retireSlot).Buffers.push_back(std::move(_quadBuffer32));
        _quadIndices16 = std::move(owner);
        _quadBuffer32 = {};
        _quadIndexCount32 = 0u;
    } else {
        const uint64_t byteSize = uint64_t{indexCount} * 4u;
        auto created = radray::GpuBuffer::Create(
            _device.GetDevice(),
            {
                .Size = byteSize,
                .Usage = radray::gpu::BufferUse::Index | radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopyDestination,
            });
        if (!created) {
            RADRAY_ERR_LOG("Cannot allocate shared 32-bit quad index buffer ({} bytes)", byteSize);
            return false;
        }
        auto buffer = created.Release();
        buffer->GetBuffer()->SetDebugName("QuadIndices32");
        if (uploadBytesOut) *uploadBytesOut += byteSize;
        uploads.push_back({
            buffer,
            0u,
            radray::RDGUploadSource::Generated(
                byteSize,
                radray::array<uint32_t, 2>{capacity, 4u},
                +[](const radray::array<uint32_t, 2>& layout, radray::RDGUploadWriteContext& context) noexcept {
                    return WriteQuadIndices(context.Bytes, layout[0], layout[1]);
                }),
        });
        if (_quadIndices16) {
            // A 32-bit shared binding can no longer draw any selected 16-bit range.
            if (_filteredIndicesBytes) {
                for (auto& mesh : _state.MeshesBySlot) {
                    if (!mesh.Active || !mesh.Layout.CutoutFaces || !mesh.Indices) continue;
                    if (retireSlot)
                        Retired(*retireSlot).Indices.push_back(std::move(mesh.Indices));
                    else
                        mesh.Indices = {};
                }
                _filteredIndicesBytes = 0;
            }
            _cutoutSpaceReady = false;
            if (retireSlot)
                Retired(*retireSlot).Indices.push_back(std::move(_quadIndices16));
            else
                _quadIndices16.Reset();
        }
        if (_quadBuffer32 && retireSlot) Retired(*retireSlot).Buffers.push_back(std::move(_quadBuffer32));
        _quadBuffer32 = std::move(buffer);
        _quadIndexCount32 = indexCount;
    }
    _quadVertexCapacity = capacity;
    ++_layerGeometryVersion[0];
    ++_layerGeometryVersion[1];
    if (grewOut) *grewOut = true;
    return true;
}

bool TerrainResidency::ResyncQuadMeshes() {
    ++_layerGeometryVersion[0];
    ++_layerGeometryVersion[1];
    for (uint32_t slotId = 1; slotId < _state.MeshesBySlot.size(); ++slotId) {
        auto& mesh = _state.MeshesBySlot[slotId];
        if (!mesh.Active || (mesh.Layout.Layer == LUCIORA_GPU_MATERIAL_TRANSLUCENT && mesh.Geometry.GetStride() != 16)) continue;
        if (!ValidateAndSyncHotSlot(slotId)) return false;
    }
    return true;
}

bool TerrainResidency::ValidateAndSyncHotSlot(uint32_t slotId) {
    auto& mesh = _state.MeshesBySlot[slotId];
    uint32_t indexPageIndex = 0u;
    uint32_t indexFirstElement = 0u;
    uint32_t indexElementCount = 0u;
    uint32_t indexStride = 0u;
    if (mesh.Layout.Layer == LUCIORA_GPU_MATERIAL_TRANSLUCENT) {
        if (!mesh.Indices) {
            RADRAY_ERR_LOG("Terrain mesh references missing indices");
            return false;
        }
        indexPageIndex = mesh.Indices.GetPageIndex();
        indexFirstElement = mesh.Indices.GetFirstElement();
        indexElementCount = mesh.Indices.GetElementCount();
        indexStride = mesh.Indices.GetStride();
    } else {
        const auto quad = QuadIndices();
        if (!quad) {
            RADRAY_ERR_LOG("Terrain mesh references missing indices");
            return false;
        }
        indexPageIndex = _quadBuffer32 ? 0u : _quadIndices16.GetPageIndex();
        indexFirstElement = quad.FirstIndex;
        indexElementCount = quad.IndexCount;
        indexStride = quad.IndexStride;
    }
    if (mesh.Layout.Ranges.empty() || mesh.Layout.Ranges.size() >= 32) {
        RADRAY_ERR_LOG("Invalid terrain range layout");
        return false;
    }
    const uint64_t vertex = mesh.Geometry.GetStride() == 16 ? 0 : mesh.Geometry.GetFirstElement();
    if (vertex > INT32_MAX) {
        RADRAY_ERR_LOG("Invalid terrain vertex offset");
        return false;
    }
    if (mesh.VertexPageId > UINT16_MAX || indexPageIndex > (UINT16_MAX >> 1)) {
        RADRAY_ERR_LOG("Terrain geometry pool page index overflow");
        return false;
    }
    mesh.FullMask = (1u << mesh.Layout.Ranges.size()) - 1;
    mesh.ValidMask = 0;
    for (uint32_t n = 0; n < mesh.Layout.Ranges.size(); ++n) {
        const auto& range = mesh.Layout.Ranges[n];
        const uint64_t first = uint64_t(indexFirstElement) + range.First;
        if (uint64_t(range.First) + range.Count > indexElementCount || first > UINT32_MAX) {
            RADRAY_ERR_LOG("Invalid terrain index range");
            return false;
        }
        if (range.Count) mesh.ValidMask |= 1u << n;
    }
    if (slotId >= _hotSlots.size()) _hotSlots.resize(size_t(slotId) + 1);
    TerrainHotSlot hot{};
    for (uint32_t a = 0; a < 3; ++a) {
        hot.MinBound[a] = float(mesh.Layout.Minimum[a]);
        hot.MaxBound[a] = float(mesh.Layout.Maximum[a]);
        if (hot.MinBound[a] >= 0 && hot.MaxBound[a] <= 16) hot.SectionBoundsAxes |= uint8_t(1u << a);
    }
    hot.FirstVertex = uint32_t(vertex);
    hot.VertexPageId = uint16_t(mesh.VertexPageId);
    hot.IndexPageId = uint16_t(indexPageIndex * 2 + (indexStride == 2u));
    hot.Layer = uint8_t(mesh.Layout.Layer);
    hot.FullMask = uint8_t(mesh.FullMask);
    hot.ValidMask = uint8_t(mesh.ValidMask);
    hot.Flags = kTerrainHotFlagActive | kTerrainHotFlagHasIndices | (mesh.Layout.FiniteBounds ? kTerrainHotFlagFiniteBounds : 0u);
    hot.IndexCount = mesh.Layout.VertexCount / 4 * 6;
    if (mesh.Layout.Layer == LUCIORA_GPU_MATERIAL_TRANSLUCENT) {
        hot.FirstIndex = indexFirstElement + mesh.Layout.Ranges[0].First;
        hot.GroupBits[6] = uint8_t(mesh.Layout.GroupBits[6]);
    } else {
        for (uint32_t g = 0; g < 7; ++g) hot.GroupBits[g] = uint8_t(mesh.Layout.GroupBits[g]);
        for (size_t r = 0; r < std::min<size_t>(6, mesh.Layout.Ranges.size()); ++r) {
            const auto& range = mesh.Layout.Ranges[r];
            const uint32_t endQuads = (range.First + range.Count) / 6;
            if (endQuads > UINT16_MAX)
                hot.Flags |= kTerrainHotFlagWideCounts;
            else
                hot.RangeEndQuads[r] = uint16_t(endQuads);
        }
    }
    _hotSlots[slotId] = hot;
    return true;
}

void ImportGeometryUpload(GeometryUpload& upload, radray::RDGBuilder& graph) {
    if (upload.CopySource) {
        if (!upload.CopyBytes) return;
        const auto src = graph.ImportPersistentOwned(upload.CopySource);
        const auto dst = graph.ImportPersistentOwned(upload.Target);
        graph.CopyBuffer(src, upload.CopySourceOffset, dst, upload.Offset, upload.CopyBytes);
        graph.MarkOutput(dst);
        return;
    }
    if (upload.Destinations.empty()) {
        const auto dst = graph.ImportPersistentOwned(upload.Target);
        graph.UploadBuffer(dst, upload.Offset, std::move(upload.Source));
        graph.MarkOutput(dst);
        return;
    }
    radray::InlineVector<radray::RDGBufferUploadDestination, 8> destinations;
    destinations.reserve(upload.Destinations.size());
    for (const auto& destination : upload.Destinations) {
        const auto dst = graph.ImportPersistentOwned(destination.Buffer);
        destinations.push_back({dst, destination.Ranges});
        graph.MarkOutput(dst);
    }
    graph.UploadBuffers({destinations.data(), destinations.size()}, std::move(upload.Source));
}

namespace {
bool UpdateInstancePool(const luciora_gpu_terrain_view_desc& view, TerrainViewCacheSlot& cache, SlotUploads slot) {
    const bool reset = view.instance_base_version == 0;
    if (view.instance_capacity > TerrainResidency::kMaxMeshSlot || !Array(view.instance_slots, view.instance_count) ||
        !view.instances_version ||
        (!reset && (!cache.PooledInstances || cache.Epoch != view.epoch ||
                    cache.InstancesVersion != view.instance_base_version || view.instance_capacity < cache.Instances.size()))) {
        RADRAY_ERR_LOG("Invalid terrain instance pool base or extent");
        return false;
    }
    std::span ids{view.instance_slots, view.instance_count};
    for (uint32_t id : ids) {
        if (id >= view.instance_capacity) {
            RADRAY_ERR_LOG("Terrain instance update exceeds pool extent");
            return false;
        }
    }
    const size_t previousSize = cache.Instances.size();
    if (reset) {
        cache.Instances.clear();
        if (view.instance_capacity <= cache.Instances.capacity() / 4) cache.Instances.shrink_to_fit();
    }
    cache.Instances.resize(view.instance_capacity);
    for (size_t i = 0; i < ids.size(); ++i) cache.Instances[ids[i]] = view.instances[i];
    if (cache.Instances.empty()) {
        if (cache.InstancePool) slot.Frame.Emplace<radray::IntrusivePtr<radray::GpuBuffer>>(std::move(cache.InstancePool));
        return true;
    }
    const auto bytes = std::as_bytes(std::span(cache.Instances));
    const bool grow = !cache.InstancePool || cache.InstancePool->GetDesc().Size < bytes.size();
    const bool shrink = reset && cache.InstancePool && cache.InstancePool->GetDesc().Size > 4096 &&
                        bytes.size() <= cache.InstancePool->GetDesc().Size / 4;
#ifdef RADRAY_ENABLE_PROFILER
    if (!grow && !shrink) {
        static uint64_t reuse = 0;
        RADRAY_PROFILE_PLOT("Luciora.Terrain.InstancePool.Reuses", double(++reuse));
    }
    if (grow || shrink) {
        static uint64_t resizeAttempts = 0;
        RADRAY_PROFILE_PLOT("Luciora.Terrain.InstancePool.ResizeAttempts", double(++resizeAttempts));
    }
#endif
    if (grow || shrink) {
#ifdef RADRAY_ENABLE_PROFILER
        const uint64_t oldCapacity = cache.InstancePool ? cache.InstancePool->GetDesc().Size : 0;
#endif
        uint64_t capacity = std::max<uint64_t>(4096, std::bit_ceil(bytes.size()));
        const uint64_t limit = slot.Frame.GetDevice().GetCapabilities().Limits.MaxBufferSize;
        if (limit) capacity = std::min(capacity, limit);
        if (capacity < bytes.size()) {
            RADRAY_ERR_LOG("Terrain instance pool exceeds device buffer limit");
            return false;
        }
        auto buffer = radray::GpuBuffer::Create(
            slot.Frame.GetDevice(),
            {.Size = capacity, .Usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::CopyDestination});
        if (!buffer) {
            RADRAY_ERR_LOG("Cannot allocate terrain instance pool");
            return false;
        }
#ifdef RADRAY_ENABLE_PROFILER
        static uint64_t resizes = 0;
        static uint64_t allocationBytes = 0;
        static uint64_t changedCapacityBytes = 0;
        RADRAY_PROFILE_PLOT("Luciora.Terrain.InstancePool.Resizes", double(++resizes));
        allocationBytes += capacity;
        RADRAY_PROFILE_PLOT("Luciora.Terrain.InstancePool.AllocationBytes", double(allocationBytes));
        changedCapacityBytes += capacity > oldCapacity ? capacity - oldCapacity : oldCapacity - capacity;
        RADRAY_PROFILE_PLOT("Luciora.Terrain.InstancePool.ChangedCapacityBytes", double(changedCapacityBytes));
#endif
        if (cache.InstancePool) slot.Frame.Emplace<radray::IntrusivePtr<radray::GpuBuffer>>(std::move(cache.InstancePool));
        cache.InstancePool = buffer.Release();
    }
    const auto upload = [&](radray::gpu::BufferRange range) {
        slot.Geometry.push_back({
            cache.InstancePool,
            range.Offset,
            radray::RDGUploadSource::BorrowedBytes(bytes.subspan(range.Offset, range.Size)),
        });
    };
    if (reset || grow || ids.size() > cache.Instances.size() / 2) {
#ifdef RADRAY_ENABLE_PROFILER
        static uint64_t fullUploads = 0;
        static uint64_t fullUploadBytes = 0;
        RADRAY_PROFILE_PLOT("Luciora.Terrain.InstancePool.FullUploads", double(++fullUploads));
        fullUploadBytes += bytes.size();
        RADRAY_PROFILE_PLOT("Luciora.Terrain.InstancePool.FullUploadBytes", double(fullUploadBytes));
#endif
        upload({0, bytes.size()});
        return true;
    }
    if (ids.empty() && previousSize == cache.Instances.size()) {
#ifdef RADRAY_ENABLE_PROFILER
        static uint64_t skippedUploads = 0;
        RADRAY_PROFILE_PLOT("Luciora.Terrain.InstancePool.SkippedUploads", double(++skippedUploads));
#endif
        return true;
    }
    auto& scratch = slot.Frame.GetScratchMemoryResource();
    std::pmr::vector<uint32_t> sorted(&scratch);
    sorted.reserve(ids.size());
    for (auto id : ids) {
        if (id < previousSize) sorted.push_back(id);
    }
    std::sort(sorted.begin(), sorted.end());
    std::pmr::vector<radray::gpu::BufferRange> ranges(&scratch);
    const auto append = [&](size_t first, size_t end) {
        const size_t beginByte = first * sizeof(luciora_gpu_instance);
        const size_t endByte = end * sizeof(luciora_gpu_instance);
        constexpr size_t kMaxGapBytes = 64;
        if (!ranges.empty() && beginByte <= ranges.back().Offset + ranges.back().Size + kMaxGapBytes) {
            ranges.back().Size = endByte - ranges.back().Offset;
        } else {
            ranges.push_back({beginByte, endByte - beginByte});
        }
    };
    for (auto id : sorted) append(id, id + 1);
    if (previousSize < cache.Instances.size()) append(previousSize, cache.Instances.size());
    if (ranges.size() == 1) {
#ifdef RADRAY_ENABLE_PROFILER
        static uint64_t partialUploads = 0;
        static uint64_t partialUploadBytes = 0;
        RADRAY_PROFILE_PLOT("Luciora.Terrain.InstancePool.PartialUploads", double(++partialUploads));
        partialUploadBytes += ranges.front().Size;
        RADRAY_PROFILE_PLOT("Luciora.Terrain.InstancePool.PartialUploadBytes", double(partialUploadBytes));
#endif
        upload(ranges.front());
    } else {
        const std::span copies = *slot.Frame.Emplace<std::pmr::vector<radray::gpu::BufferRange>>(ranges.begin(), ranges.end(), &slot.Frame.GetMemoryResource());
        size_t packedSize = 0;
        for (const auto& range : copies) packedSize += range.Size;
#ifdef RADRAY_ENABLE_PROFILER
        static uint64_t scatteredUploads = 0;
        static uint64_t scatteredUploadBytes = 0;
        RADRAY_PROFILE_PLOT("Luciora.Terrain.InstancePool.ScatteredUploads", double(++scatteredUploads));
        scatteredUploadBytes += packedSize;
        RADRAY_PROFILE_PLOT("Luciora.Terrain.InstancePool.ScatteredUploadBytes", double(scatteredUploadBytes));
#endif
        struct Source {
            std::span<const radray::byte> Mirror;
            std::span<const radray::gpu::BufferRange> Ranges;
        };
        auto source = radray::RDGUploadSource::Generated(
            packedSize,
            Source{bytes, copies},
            +[](const Source& src, radray::RDGUploadWriteContext& ctx) noexcept {
                auto* out = ctx.Bytes.data();
                for (const auto& range : src.Ranges) {
                    std::memcpy(out, src.Mirror.data() + range.Offset, range.Size);
                    out += range.Size;
                }
                return true;
            });
        auto* target = slot.Frame.Emplace<GeometryCopyDestination>(cache.InstancePool, copies);
        slot.Geometry.push_back({{}, 0, std::move(source), {target, 1}});
    }
    return true;
}
}  // namespace

bool TerrainResidency::BuildLogicalInputs(uint32_t layer, SlotUploads slot, TerrainFrame& frame) const {
    const auto& cache = slot.Cache;
    if (!cache.HasDrawIds || cache.DrawIds.size() != cache.Visible.size()) return false;
    auto& scratch = slot.Frame.GetScratchMemoryResource();
    auto& records = *slot.Frame.Emplace<std::pmr::vector<TerrainFrame::LogicalRecord>>(&slot.Frame.GetMemoryResource());
    std::pmr::unordered_map<uint32_t, size_t> assigned(&scratch);
    uint64_t extent = 0;
    std::pmr::unordered_map<uint32_t, uint32_t> offsets(&scratch);
    std::pmr::vector<uint32_t> quads(&scratch);
    for (uint32_t itemIndex : cache.LayerItems[layer]) {
        const auto& item = cache.Visible[itemIndex];
        const auto ids = cache.DrawIds[itemIndex];
        extent = std::max(extent, uint64_t(item.first_instance) + item.instance_count);
        if (ids.first_instance == UINT32_MAX) continue;
        const auto& mesh = _state.MeshesBySlot[item.mesh];
        const auto& hot = _hotSlots[item.mesh];
        if (ids.first_instance > INT32_MAX || uint64_t(ids.base_vertex) + mesh.Layout.VertexCount > uint64_t(INT32_MAX) + 1 ||
            item.instance_count - 1 > INT32_MAX - ids.first_instance) return false;
        uint32_t offset = UINT32_MAX;
        if (!mesh.Layout.CutoutFaces && !mesh.Layout.OriginalQuadGroups.empty()) {
            auto [it, inserted] = offsets.try_emplace(uint32_t(item.mesh), uint32_t(quads.size()));
            offset = it->second;
            if (inserted) {
                const uint32_t count = mesh.Layout.VertexCount / 4;
                if (quads.size() + count > UINT32_MAX / sizeof(uint32_t)) return false;
                quads.resize(quads.size() + count);
                if (!WriteOriginalQuadMap(std::span(quads).subspan(offset), mesh.Layout)) return false;
            }
        }
        for (uint32_t j = 0; j < item.instance_count; ++j) {
            const auto physical = item.first_instance + j;
            auto [it, added] = assigned.try_emplace(physical, records.size());
            if (added) records.push_back({physical, {frame.Instances[physical], ids.first_instance + j, ids.base_vertex, hot.FirstVertex, offset, mesh.Geometry.GetFirstElement(), mesh.Geometry.GetFirstElement() + mesh.Layout.VertexCount / 2}});
            const auto& record = records[it->second].Value;
            if (!added && (record.OriginalInstance != ids.first_instance + j || record.OriginalVertex != ids.base_vertex ||
                           record.PhysicalVertex != hot.FirstVertex || record.QuadOffset != offset)) {
                RADRAY_ERR_LOG("Conflicting terrain draw IDs for instance slot {} in layer {}", physical, layer);
                return false;
            }
        }
    }
    if (quads.empty()) quads.push_back(0);
    frame.OriginalQuads[layer] = *slot.Frame.Emplace<std::pmr::vector<uint32_t>>(quads.begin(), quads.end(), &slot.Frame.GetMemoryResource());
    const auto bySlot = [](const auto& a, const auto& b) { return a.Slot < b.Slot; };
    if (!std::is_sorted(records.begin(), records.end(), bySlot)) std::sort(records.begin(), records.end(), bySlot);
    frame.LogicalInstances[layer] = records;
    frame.LogicalBytes[layer] = extent * sizeof(TerrainFrame::LogicalInstance);
    return true;
}

void TerrainResidency::GatherShadowCasters(SlotUploads slot, TerrainFrame& frame) {
    auto& casters = *slot.Frame.Emplace<std::pmr::vector<TerrainFrame::ShadowCaster>>(&slot.Frame.GetMemoryResource());
    casters.reserve(slot.Cache.Visible.size());
    const auto& camera = frame.Parameters.camera_block;
    auto append = [&](const TerrainMesh& mesh, const luciora_gpu_instance& instance) {
        const auto& origin = instance.origin;
        TerrainFrame::ShadowCaster caster{instance, mesh.Geometry.GetGpuBuffer(), mesh.Geometry.GetFirstElement(), mesh.Layout.VertexCount, mesh.Geometry.GetStride(), mesh.VertexPageId, mesh.Layout.Layer == LUCIORA_GPU_MATERIAL_CUTOUT, mesh.Layout.Layer == LUCIORA_GPU_MATERIAL_TRANSLUCENT, mesh.Layout.Filters, mesh.Layout.Blockers, {}, {}};
        float distanceSquared = 0;
        // Bounds are local to this placement. Allow for the vertex displacement
        // of cutout foliage and free water corners, including wakes and storms.
        const float padding = caster.Cutout || caster.Translucent ? .5f : .001f;
        for (uint32_t axis = 0; axis < 3; ++axis) {
            const double lo = mesh.Layout.FiniteBounds ? mesh.Layout.Minimum[axis] : -1.;
            const double hi = mesh.Layout.FiniteBounds ? mesh.Layout.Maximum[axis] : 17.;
            caster.Center[axis] = float((lo + hi) * .5);
            caster.Extent[axis] = float((hi - lo) * .5) + padding;
            const auto offset = float(int64_t(origin[axis]) - camera[axis]) - frame.Parameters.camera_fraction[axis];
            const float separation = std::max(0.f, std::abs(offset + caster.Center[axis]) - caster.Extent[axis]);
            distanceSquared += separation * separation;
        }
        // The sun can sweep the full cylinder. Defer the tighter directional
        // and receiver tests until the lighting basis for this view is known.
        if (distanceSquared <= UrpLighting::kCasterRangeSquared) casters.push_back(caster);
    };
    // Pooled sections keep one stable origin until their mesh is retired. Ordinary instance lists have
    // no such lifetime guarantee, so only their current placements can cast a shadow.
    for (const auto& item : slot.Cache.Visible) {
        if (item.mesh >= _state.MeshesBySlot.size() || uint64_t(item.first_instance) + item.instance_count > frame.Instances.size()) continue;
        auto& mesh = _state.MeshesBySlot[item.mesh];
        if (!mesh.Active || (mesh.Layout.Layer == LUCIORA_GPU_MATERIAL_TRANSLUCENT && mesh.Geometry.GetStride() != 16)) continue;
        if (slot.Cache.PooledInstances && item.instance_count == 1) {
            mesh.ShadowOrigin = frame.Instances[item.first_instance];
        } else {
            mesh.ShadowOrigin.reset();
            for (const auto& instance : frame.Instances.subspan(item.first_instance, item.instance_count))
                append(mesh, instance);
        }
    }
    if (slot.Cache.PooledInstances)
        for (const auto& mesh : _state.MeshesBySlot)
            if (mesh.Active && mesh.ShadowOrigin) append(mesh, *mesh.ShadowOrigin);
    frame.Casters = casters;
    frame.ShadowIndices = QuadIndices();
}

bool TerrainResidency::PrepareFrame(
    const luciora_gpu_terrain_view_desc& f,
    const MeshPassResources& resources,
    SlotUploads slot,
    TerrainFrame& frame) {
    RADRAY_PROFILE_SCOPE_N("Luciora.Terrain.Prepare");

    constexpr uint32_t kAllowedFlags = LUCIORA_GPU_FRAME_RGSS | LUCIORA_GPU_FRAME_IMPROVED_TRANSPARENCY | LUCIORA_GPU_FRAME_WIREFRAME |
                                       LUCIORA_GPU_FRAME_REUSE_VISIBLE | LUCIORA_GPU_FRAME_REUSE_INSTANCES | LUCIORA_GPU_FRAME_INSTANCE_POOL |
                                       LUCIORA_GPU_FRAME_TERRAIN_COMPAT_SOLID | LUCIORA_GPU_FRAME_TERRAIN_COMPAT_CUTOUT | LUCIORA_GPU_FRAME_TERRAIN_COMPAT_TRANSLUCENT |
                                       LUCIORA_GPU_FRAME_TERRAIN_VISIBLE_IDS | LUCIORA_GPU_FRAME_TERRAIN_LOGICAL_SOLID | LUCIORA_GPU_FRAME_TERRAIN_LOGICAL_CUTOUT | LUCIORA_GPU_FRAME_TERRAIN_LOGICAL_TRANSLUCENT | LUCIORA_GPU_FRAME_TERRAIN_CASTERS;
    if (f.struct_size != sizeof(f) || (f.flags & ~kAllowedFlags) || !f.epoch || f.epoch < _state.Epoch ||
        !Array(f.indices, f.index_count, 65536) || !Array(f.meshes, f.mesh_count, 65536) ||
        !Array(f.removed_meshes, f.removed_mesh_count) || !Array(f.visible, f.visible_count) || !Array(f.instances, f.instance_count)) {
        RADRAY_ERR_LOG("Invalid frame layout, epoch or array: sequence={} epoch={} resident_epoch={}", f.output_sequence, f.epoch, _state.Epoch);
        return false;
    }
    const bool wireframe = (f.flags & LUCIORA_GPU_FRAME_WIREFRAME) != 0;
    const bool oit = (f.flags & LUCIORA_GPU_FRAME_IMPROVED_TRANSPARENCY) != 0;
    const uint32_t compatLayers = (f.flags / LUCIORA_GPU_FRAME_TERRAIN_COMPAT_SOLID) & 7u;
    const bool translucentOverride = (compatLayers & (1u << Translucent)) != 0;
    const bool hasDrawIds = (f.flags & LUCIORA_GPU_FRAME_TERRAIN_VISIBLE_IDS) != 0;
    const uint32_t logicalLayers = (f.flags / LUCIORA_GPU_FRAME_TERRAIN_LOGICAL_SOLID) & 7u;
    if (logicalLayers && !hasDrawIds) return false;
    const bool pooled = (f.flags & LUCIORA_GPU_FRAME_INSTANCE_POOL) != 0;
    const bool reuseVisible = (f.flags & LUCIORA_GPU_FRAME_REUSE_VISIBLE) != 0;
    const bool reuseInstances = (f.flags & LUCIORA_GPU_FRAME_REUSE_INSTANCES) != 0;
    if (wireframe && !resources.SupportsWireframe()) {
        RADRAY_ERR_LOG("Terrain wireframe unsupported on this device");
        return false;
    }
    if (reuseInstances && !reuseVisible) {
        RADRAY_ERR_LOG("LUCIORA_GPU_FRAME_REUSE_INSTANCES requires LUCIORA_GPU_FRAME_REUSE_VISIBLE");
        return false;
    }
    auto& cache = slot.Cache;
    if (cache.Epoch && cache.Epoch != f.epoch) cache = TerrainViewCacheSlot{};
    auto& draws = cache.Draws;
    const bool warm = cache.Epoch == f.epoch;
    if (reuseVisible) {
        if (pooled != cache.PooledInstances || hasDrawIds != cache.HasDrawIds || !warm || f.epoch != _state.Epoch ||
            f.visible_count || f.mesh_count || f.removed_mesh_count) {
            RADRAY_ERR_LOG(
                "Invalid LUCIORA_GPU_FRAME_REUSE_VISIBLE usage: cached={} epoch={} vis={} meshes={} removed={}",
                warm, f.epoch, f.visible_count, f.mesh_count, f.removed_mesh_count);
            return false;
        }
        if (reuseInstances && (f.instance_count || (pooled && (!f.instance_base_version ||
                                                               f.instance_base_version != f.instances_version ||
                                                               f.instance_capacity != cache.Instances.size())))) {
            RADRAY_ERR_LOG("Invalid LUCIORA_GPU_FRAME_REUSE_INSTANCES usage: cached={} instances={}", warm, f.instance_count);
            return false;
        }
    }
    auto& state = _state;
    frame = {};
    frame.Parameters = f;
    frame.Draws = &draws;
    frame.Geometry = &slot.Geometry;
    auto& scalar = frame.Parameters;
    scalar.indices = nullptr;
    scalar.meshes = nullptr;
    scalar.removed_meshes = nullptr;
    scalar.visible = nullptr;
    scalar.instances = nullptr;
    scalar.instance_slots = nullptr;

    if (f.epoch != state.Epoch) {
        for (auto& owner : state.MeshesBySlot) {
            if (owner.Active) {
                RetireMesh(owner, slot.Frame);
            }
        }
        state.MeshesBySlot.clear();
        _hotSlots.clear();
        if (state.Epoch && !f.mesh_count && !f.visible_count) {
            state.MeshesBySlot.shrink_to_fit();
            _hotSlots.shrink_to_fit();
            _changedSlotsScratch = radray::vector<uint32_t>{};
            _fastPageBuckets = {};
            _fastOitBuckets = radray::vector<FastOitBucket>{};
            _fastClassicTranslucent = radray::vector<FastClassicTranslucentItem>{};
            _classicBounds = radray::vector<ProjectedTerrainBounds>{};
            _classicBoundsState = radray::vector<uint8_t>{};
            _oitPageLookup.clear();
            _oitPageLookup.rehash(0);
        }
        state.ResidentMeshCount = 0;
        for (auto& v : _layerGeometryVersion) ++v;
    }
    if (f.epoch != state.Epoch) {
        _retireQuadSpace = state.Epoch && !f.mesh_count && !f.visible_count;
        if (_retireQuadSpace) _cutoutSpaceReady = false;
    }
    state.Epoch = f.epoch;

    uint64_t uploadBytes = 0;
#ifdef RADRAY_ENABLE_PROFILER
    uint64_t visibleCacheHits = 0;
    uint64_t visibleCacheMisses = 0;
    uint64_t originsCacheHits = 0;
    uint64_t originsCacheMisses = 0;
    uint64_t instancesCacheHits = 0;
    uint64_t instancesCacheMisses = 0;
    uint64_t layerColdMisses = 0;
    uint64_t layerPolicyMisses = 0;
    uint64_t layerVisibleMisses = 0;
    uint64_t layerPartitionMisses = 0;
    uint64_t layerInputMisses = 0;
    uint64_t layerInvalidMisses = 0;
    uint64_t layerGeometryMisses = 0;
    uint64_t layerCameraMisses = 0;
    radray::array<uint64_t, 3> layerCacheHits{};
    radray::array<uint64_t, 3> layerCacheMisses{};
#endif
    if (f.removed_mesh_count) {
        for (uint32_t i = 0; i < f.removed_mesh_count; ++i) {
            const uint64_t rawId = f.removed_meshes[i];
            if (!rawId || rawId >= state.MeshesBySlot.size()) continue;
            auto& owner = state.MeshesBySlot[size_t(rawId)];
            if (!owner.Active) continue;
            ++_layerGeometryVersion[owner.Layout.Layer];
            ++_partitionVersion;
            if (rawId < _hotSlots.size()) _hotSlots[size_t(rawId)] = {};
            --state.ResidentMeshCount;
            RetireMesh(owner, slot.Frame);
        }
    }

    uint32_t needed = _quadVertexCapacity;
    uint32_t maxMeshSlot = 0;
    for (const auto& x : std::span{f.meshes, f.mesh_count}) {
        if (!x.id || x.id > kMaxMeshSlot || !x.vertices || !x.layout || !x.vertex_count || x.vertex_count % 4 ||
            x.vertex_count > 1048576 || x.layer > LUCIORA_GPU_MATERIAL_TRANSLUCENT) {
            RADRAY_ERR_LOG("Invalid terrain mesh: id={} vertices={} layer={}", x.id, x.vertex_count, uint32_t(x.layer));
            return false;
        }
        maxMeshSlot = std::max(maxMeshSlot, uint32_t(x.id));
        if (x.layer != LUCIORA_GPU_MATERIAL_TRANSLUCENT || resources.UsesShadowMap()) needed = std::max(needed, x.vertex_count);
    }
    if (maxMeshSlot >= state.MeshesBySlot.size()) {
        state.MeshesBySlot.resize(size_t(maxMeshSlot) + 1);
    }
    if (maxMeshSlot >= _hotSlots.size()) {
        _hotSlots.resize(size_t(maxMeshSlot) + 1);
    }
    if (resources.UsesShadowMap() && !_shadowsActive) {
        for (const auto& mesh : state.MeshesBySlot)
            if (mesh.Active) needed = std::max(needed, mesh.Layout.VertexCount);
    }
    _shadowsActive = resources.UsesShadowMap();
    bool quadGrew = false;
    if (!EnsureQuadIndices(needed, slot.Geometry, &slot.Frame, &uploadBytes, &quadGrew)) return false;

    const auto emitRelocation = [&](std::optional<GeometryRelocation>& relocation, uint32_t layer) {
        if (!relocation) return;
        slot.Frame.Emplace<radray::IntrusivePtr<radray::GpuBuffer>>(relocation->Source);
        if (relocation->CopyBytes) {
            slot.Geometry.push_back({
                .Target = relocation->Destination,
                .CopySource = std::move(relocation->Source),
                .CopyBytes = relocation->CopyBytes,
            });
        }
        ++_layerGeometryVersion[layer];
        relocation.reset();
    };

    const uint32_t maxCompactQuadCap = _config.CompactQuadMaxIndexCapacity ? _config.CompactQuadMaxIndexCapacity : (4u << 20);
    if (!_cutoutSpaceReady && !_quadBuffer32 && _quadIndices16 && maxCompactQuadCap > _quadIndices16.GetElementCount() &&
        std::ranges::any_of(std::span{f.meshes, f.mesh_count}, [](const auto& mesh) { return mesh.layout->flags & LUCIORA_GPU_TERRAIN_LAYOUT_CUTOUT_FACES; })) {
        // Reserve on first use so every selected and unselected draw keeps the same index binding.
        std::optional<GeometryRelocation> relocation;
        auto reserve = _compactQuadPool->Allocate(maxCompactQuadCap - _quadIndices16.GetElementCount(), relocation);
        _cutoutSpaceReady = reserve && reserve->GetPageIndex() == _quadIndices16.GetPageIndex();
        if (relocation) {
            emitRelocation(relocation, Cutout);
            ++_layerGeometryVersion[Solid];
        }
    }
    std::optional<GeometryRelocation> translucentVertexReloc;
    std::optional<GeometryRelocation> translucentIndexReloc, narrowIndexReloc;
    if (f.mesh_count || f.index_count || f.removed_mesh_count) {
        _quietShrinkFrames = 0;
    } else if (++_quietShrinkFrames >= 120u) {
        _quietShrinkFrames = 0;
        if ((!_packedVertices || !EvacuateSparseVertexPage(*_packedVertices, 16, slot)) && !EvacuateSparseVertexPage(*_vertices, 28, slot) && _compactVertices)
            EvacuateSparseVertexPage(*_compactVertices, 24, slot);
        _translucentVertices->TryShrinkSinglePage(translucentVertexReloc);
        _indices->TryShrinkSinglePage(translucentIndexReloc);
        if (_narrowIndices) _narrowIndices->TryShrinkSinglePage(narrowIndexReloc);
        emitRelocation(narrowIndexReloc, LUCIORA_GPU_MATERIAL_TRANSLUCENT);
        emitRelocation(translucentVertexReloc, LUCIORA_GPU_MATERIAL_TRANSLUCENT);
        emitRelocation(translucentIndexReloc, LUCIORA_GPU_MATERIAL_TRANSLUCENT);
    }

    if (f.mesh_count || f.index_count || quadGrew) {
        if (f.mesh_count) ++_partitionVersion;
        const uint64_t syncStamp = ++_syncStamp;
        _changedSlotsScratch.clear();
        const auto markChanged = [&](uint32_t slotId) {
            auto& m = state.MeshesBySlot[slotId];
            if (m.DirtyStamp != syncStamp) {
                m.DirtyStamp = syncStamp;
                _changedSlotsScratch.push_back(slotId);
            }
        };
        if (quadGrew) {
            for (uint32_t slotId = 1; slotId < state.MeshesBySlot.size(); ++slotId) {
                const auto& mesh = state.MeshesBySlot[slotId];
                if (mesh.Active && mesh.Layout.Layer != LUCIORA_GPU_MATERIAL_TRANSLUCENT) markChanged(slotId);
            }
        }

        std::pmr::vector<TerrainMeshWrite> meshWrites(&slot.Frame.GetScratchMemoryResource());
        meshWrites.reserve(size_t(f.mesh_count) + f.index_count);
        for (const auto& x : std::span{f.meshes, f.mesh_count}) {
            TerrainMesh mesh;
            mesh.Active = true;
            const bool compact = (x.layout->flags & LUCIORA_GPU_TERRAIN_LAYOUT_COMPACT_POSITION) != 0;
            const bool packed = (x.layout->flags & LUCIORA_GPU_TERRAIN_LAYOUT_PACKED) != 0;
            const std::span<const radray::byte> vertexBytes{static_cast<const radray::byte*>(x.vertices), packed ? x.layout->packed_bytes : size_t(x.vertex_count) * (compact ? 24 : 28)};
            if (packed && !_packedVertices) {
                auto& gpu = _device.GetDevice();
                if (!PagedGeometryPool::Create(gpu, {
                                                        .Stride = 16,
                                                        .InitialPageCapacity = DefaultElementsForMiB(gpu, 16, 16),
                                                        .MaxPageCapacity = DefaultElementsForMiB(gpu, 64, 16),
                                                        .Usage = radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopySource,
                                                        .DebugNamePrefix = "TerrainFaceTexels",
                                                    },
                                               _packedVertices)) return false;
            }
            if (!BuildPreanalyzedTerrainMeshLayout(*x.layout, x.vertex_count, x.layer, mesh.Layout)) return false;
            if (compact && !_compactVertices) {
                auto& gpuDevice = _device.GetDevice();
                const auto [compactInit, compactMax] = ResolvePoolCapacities(
                    _config.CompactVertexPageCapacity,
                    _config.CompactVertexMaxPageCapacity,
                    DefaultElementsForMiB(gpuDevice, 32, 24),
                    DefaultElementsForMiB(gpuDevice, 64, 24));
                if (!PagedGeometryPool::Create(
                        gpuDevice,
                        {
                            .Stride = 24u,
                            .InitialPageCapacity = compactInit,
                            .MaxPageCapacity = compactMax,
                            .Usage = radray::gpu::BufferUse::Vertex | radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopySource,
                            .DebugNamePrefix = "TerrainHalf",
                        },
                        _compactVertices)) {
                    return false;
                }
            }
            auto allocation = packed ? _packedVertices->AllocateMostFilled(x.layout->packed_bytes / 16) : x.layer == LUCIORA_GPU_MATERIAL_TRANSLUCENT ? _translucentVertices->Allocate(x.vertex_count, translucentVertexReloc)
                                                                                                                                                      : (compact ? _compactVertices : _vertices)->AllocateMostFilled(x.vertex_count);
            if (!allocation) {
                RADRAY_ERR_LOG("Cannot allocate terrain vertices");
                return false;
            }
            mesh.Geometry = std::move(*allocation);
            if (x.layer == LUCIORA_GPU_MATERIAL_CUTOUT) {
                _cutoutVertexBytes += mesh.Geometry.GetByteSize();
                if (compact) _compactCutoutBytes += mesh.Geometry.GetByteSize();
            }
            mesh.VertexPageId = mesh.Geometry.GetPageIndex() * 3 + (packed ? 2 : uint32_t(compact));
            uploadBytes += vertexBytes.size();
            const uint32_t slotId = uint32_t(x.id);
            meshWrites.push_back({
                uint8_t(packed ? 4u : x.layer == LUCIORA_GPU_MATERIAL_TRANSLUCENT ? 1u
                                                                                  : 0u),
                mesh.VertexPageId,
                mesh.Geometry.GetGpuBuffer(),
                mesh.Geometry.GetByteOffset(),
                vertexBytes,
            });
            auto& previous = state.MeshesBySlot[slotId];
            if (previous.Active) {
                ++_layerGeometryVersion[previous.Layout.Layer];
                if (x.layer == LUCIORA_GPU_MATERIAL_TRANSLUCENT && previous.Layout.Layer == x.layer) mesh.Indices = std::move(previous.Indices);
                RetireMesh(previous, slot.Frame);
            } else {
                ++state.ResidentMeshCount;
            }
            ++_layerGeometryVersion[x.layer];
            previous = std::move(mesh);
            markChanged(slotId);
        }

        for (const auto& x : std::span{f.indices, f.index_count}) {
            if (!x.mesh_id || x.mesh_id >= state.MeshesBySlot.size()) {
                RADRAY_ERR_LOG("Invalid transparent index update: mesh={} count={}", x.mesh_id, x.count);
                return false;
            }
            auto& mesh = state.MeshesBySlot[size_t(x.mesh_id)];
            if (!mesh.Active || mesh.Layout.Layer != LUCIORA_GPU_MATERIAL_TRANSLUCENT || (x.index_stride != 0 && x.index_stride != 2 && x.index_stride != 4) ||
                !Array(static_cast<const radray::byte*>(x.indices), x.count, 16u << 20) || x.count != mesh.Layout.VertexCount / 4 * 6) {
                RADRAY_ERR_LOG("Invalid transparent index update: mesh={} count={}", x.mesh_id, x.count);
                return false;
            }
            const bool narrow = x.index_stride == 2;
            if (narrow && !_narrowIndices) {
                const auto [narrowInit, narrowMax] = ResolvePoolCapacities(
                    _config.NarrowIndexPageCapacity,
                    _config.NarrowIndexMaxPageCapacity,
                    512u << 10,
                    64u << 20);
                if (!ElasticGeometryPool::Create(
                        _device.GetDevice(),
                        {
                            .Stride = 2u,
                            .InitialPageCapacity = narrowInit,
                            .MaxPageCapacity = narrowMax,
                            .Usage = radray::gpu::BufferUse::Index | radray::gpu::BufferUse::Resource | radray::gpu::BufferUse::CopySource,
                            .DebugNamePrefix = "TerrainSortedIndices16",
                        },
                        _narrowIndices)) {
                    return false;
                }
            }
            auto allocation = narrow ? _narrowIndices->Allocate(x.count, narrowIndexReloc)
                                     : _indices->Allocate(x.count, translucentIndexReloc);
            if (!allocation) {
                RADRAY_ERR_LOG("Cannot allocate terrain indices");
                return false;
            }
            auto& owner = *allocation;
            uploadBytes += owner.GetByteSize();
            meshWrites.push_back({
                uint8_t(narrow ? 3 : 2),
                owner.GetPageIndex(),
                owner.GetGpuBuffer(),
                owner.GetByteOffset(),
                {static_cast<const radray::byte*>(x.indices), size_t(x.count) * owner.GetStride()},
            });
            if (mesh.Indices) Retired(slot.Frame).Indices.push_back(std::move(mesh.Indices));
            mesh.Indices = std::move(owner);
            ++_layerGeometryVersion[LUCIORA_GPU_MATERIAL_TRANSLUCENT];
            markChanged(uint32_t(x.mesh_id));
        }

        const auto finalTranslucentVertices = translucentVertexReloc ? translucentVertexReloc->Destination : radray::IntrusivePtr<radray::GpuBuffer>{};
        const auto finalTranslucentIndices = translucentIndexReloc ? translucentIndexReloc->Destination : radray::IntrusivePtr<radray::GpuBuffer>{};
        emitRelocation(translucentVertexReloc, LUCIORA_GPU_MATERIAL_TRANSLUCENT);
        emitRelocation(translucentIndexReloc, LUCIORA_GPU_MATERIAL_TRANSLUCENT);
        const auto finalNarrow = narrowIndexReloc ? narrowIndexReloc->Destination : radray::IntrusivePtr<radray::GpuBuffer>{};
        emitRelocation(narrowIndexReloc, LUCIORA_GPU_MATERIAL_TRANSLUCENT);
        if (finalTranslucentVertices || finalTranslucentIndices || finalNarrow) {
            for (auto& write : meshWrites) {
                if (write.PageId != 0) continue;
                if (write.PoolTag == 1u && finalTranslucentVertices) {
                    write.Buffer = finalTranslucentVertices;
                } else if (write.PoolTag == 2u && finalTranslucentIndices) {
                    write.Buffer = finalTranslucentIndices;
                } else if (write.PoolTag == 3u && finalNarrow) {
                    write.Buffer = finalNarrow;
                }
            }
        }

        PackTerrainMeshWrites(meshWrites, slot);
        for (uint32_t slotId : _changedSlotsScratch) {
            if (!ValidateAndSyncHotSlot(slotId)) return false;
        }
    }

    std::span<const luciora_gpu_visible_item> activeVisible;
    std::span<const luciora_gpu_instance> activeInstances;
    const bool sameMode = pooled == cache.PooledInstances;
    const bool visibleIdentical = reuseVisible || (sameMode && hasDrawIds == cache.HasDrawIds && cache.MatchesVisible(f));
    const bool originsIdentical = pooled
                                      ? f.instance_base_version && f.origins_version && f.origins_version == cache.OriginsVersion
                                      : sameMode && (reuseInstances || cache.MatchesOrigins(f));
    const bool instancesIdentical = !pooled && sameMode && (reuseInstances || cache.MatchesInstances(f));
#ifdef RADRAY_ENABLE_PROFILER
    visibleCacheHits += visibleIdentical;
    visibleCacheMisses += !visibleIdentical;
    originsCacheHits += originsIdentical;
    originsCacheMisses += !originsIdentical;
    instancesCacheHits += instancesIdentical;
    instancesCacheMisses += !instancesIdentical;
#endif
    if (!visibleIdentical) {
        if (f.visible_count)
            cache.Visible.assign(f.visible, f.visible + f.visible_count);
        else
            cache.Visible.clear();
        cache.HasDrawIds = hasDrawIds;
        cache.DrawIds.clear();
        if (hasDrawIds && f.visible_count) {
            const auto* ids = reinterpret_cast<const luciora_gpu_terrain_draw_ids*>(f.visible + f.visible_count);
            cache.DrawIds.assign(ids, ids + f.visible_count);
        }
        cache.PartitionVersion = 0;
    }
    if (!reuseVisible) cache.VisibleVersion = f.visible_version;
    if (pooled) {
        if (!UpdateInstancePool(f, cache, slot)) return false;
        frame.PersistentInstances = cache.InstancePool;
        cache.InstanceBuffer = {};
    } else if (!instancesIdentical) {
        cache.InstancePool = nullptr;
        if (f.instance_count)
            cache.Instances.assign(f.instances, f.instances + f.instance_count);
        else
            cache.Instances.clear();
    }
    cache.PooledInstances = pooled;
    if (!reuseInstances || pooled) {
        cache.OriginsVersion = f.origins_version;
        cache.InstancesVersion = f.instances_version;
    }
    activeVisible = cache.Visible;
    activeInstances = cache.Instances;

    frame.Instances = activeInstances;
    radray::array<size_t, 3> visibleCounts{};
    [[maybe_unused]] uint64_t totalBuiltBatches = 0;
    [[maybe_unused]] uint64_t totalBuiltRecords = 0;
    [[maybe_unused]] uint64_t uploadedIndirectBytes = 0;

    {
        const auto eye = ComputeTerrainEye(f);
        const radray::array<int32_t, 3> camBlock{f.camera_block[0], f.camera_block[1], f.camera_block[2]};
        const radray::array<double, 3> fracEye{
            double(f.camera_fraction[0]) + eye.Offset[0],
            double(f.camera_fraction[1]) + eye.Offset[1],
            double(f.camera_fraction[2]) + eye.Offset[2],
        };
        const bool fracEyeFinite = eye.Valid && std::isfinite(fracEye[0]) && std::isfinite(fracEye[1]) && std::isfinite(fracEye[2]);

        bool classicReordered = false;
        const bool sameDrawPolicy = warm && draws.Oit == oit && draws.Wireframe == wireframe &&
                                    draws.Resources == &resources && draws.CompatLayers == (compatLayers | (logicalLayers << 3));
        const bool canReuseCache = sameDrawPolicy && visibleIdentical && cache.PartitionVersion == _partitionVersion;
        if (visibleIdentical && cache.PartitionVersion == _partitionVersion && cache.MaxInstanceEnd > activeInstances.size()) {
            RADRAY_ERR_LOG("Cached visible instance range exceeds current instance count");
            return false;
        }
        radray::array<bool, 3> layerHit{false, false, false};
        if (canReuseCache) {
            for (uint32_t layer = 0; layer < 2; ++layer) {
                if (!originsIdentical) {
                    RADRAY_PROFILE_COUNTER_INC(layerInputMisses);
                    continue;
                }
                if (!cache.Layers[layer].Valid) {
                    RADRAY_PROFILE_COUNTER_INC(layerInvalidMisses);
                    continue;
                }
                if (cache.Layers[layer].GeometryVersion != _layerGeometryVersion[layer]) {
                    RADRAY_PROFILE_COUNTER_INC(layerGeometryMisses);
                    continue;
                }
                if ((compatLayers & (1u << layer)) ||
                    cache.Layers[layer].Crossing.Matches(camBlock, fracEye, fracEyeFinite, _hotSlots, activeInstances)) {
                    layerHit[layer] = true;
                } else {
                    RADRAY_PROFILE_COUNTER_INC(layerCameraMisses);
                }
            }
            if (!cache.Layers[2].Valid) {
                RADRAY_PROFILE_COUNTER_INC(layerInvalidMisses);
            } else if (cache.Layers[2].GeometryVersion != _layerGeometryVersion[2]) {
                RADRAY_PROFILE_COUNTER_INC(layerGeometryMisses);
            } else if (cache.Layers[2].ClassicReordered && !originsIdentical) {
                RADRAY_PROFILE_COUNTER_INC(layerInputMisses);
            } else if (cache.Layers[2].ClassicReordered && !MatchesClassicCamera(cache.Layers[2], f)) {
                RADRAY_PROFILE_COUNTER_INC(layerCameraMisses);
            } else {
                layerHit[2] = true;
            }
        } else if (!warm) {
            RADRAY_PROFILE_COUNTER_ADD(layerColdMisses, 3);
        } else if (!sameDrawPolicy) {
            RADRAY_PROFILE_COUNTER_ADD(layerPolicyMisses, 3);
        } else if (!visibleIdentical) {
            RADRAY_PROFILE_COUNTER_ADD(layerVisibleMisses, 3);
        } else if (cache.PartitionVersion != _partitionVersion) {
            RADRAY_PROFILE_COUNTER_ADD(layerPartitionMisses, 3);
        }

        if (!sameDrawPolicy) {
            draws.Clear();
            layerHit = {false, false, false};
        } else {
            for (uint32_t layer = 0; layer < 3; ++layer) {
                if (layerHit[layer]) continue;
                draws.Layers[layer].Clear();
            }
        }
#ifdef RADRAY_ENABLE_PROFILER
        for (size_t layer = 0; layer < 3; ++layer) {
            layerCacheHits[layer] += layerHit[layer];
            layerCacheMisses[layer] += !layerHit[layer];
        }
#endif
        draws.Oit = oit;
        draws.Resources = &resources;
        draws.Wireframe = wireframe;
        draws.CompatLayers = compatLayers | (logicalLayers << 3);

        for (uint32_t layer = 0; layer < 3; ++layer) {
            if (layerHit[layer]) visibleCounts[layer] = cache.Layers[layer].VisibleCount;
        }

        const bool anyDirty = !layerHit[0] || !layerHit[1] || !layerHit[2];
        if (anyDirty) {
            for (uint32_t layer = 0; layer < 2; ++layer) {
                if (layerHit[layer]) continue;
                auto& crossing = cache.Layers[layer].Crossing;
                crossing.Reset(camBlock, fracEye, fracEyeFinite);
                for (auto& bucket : _fastPageBuckets[layer]) {
                    bucket.Args.clear();
                    bucket.RepSlotId = 0;
                    bucket.HasNonZeroFirstInstance = false;
                }
            }
            if (!layerHit[2]) {
                if (oit) {
                    for (auto& bucket : _fastOitBuckets) bucket.Args.clear();
                    _fastOitBuckets.clear();
                    _oitPageLookup.clear();
                } else {
                    _fastClassicTranslucent.clear();
                }
            }

            const uint32_t quadBaseFirstIndex = _quadBuffer32 ? 0u : (_quadIndices16 ? _quadIndices16.GetFirstElement() : 0u);
            const auto* hotData = _hotSlots.data();
            const size_t hotCount = _hotSlots.size();
            const auto* meshesData = state.MeshesBySlot.data();
            const auto* instancesData = activeInstances.data();
            const size_t instanceCountTotal = activeInstances.size();
            size_t lastOitBucket = 0;

            radray::array<radray::InlineVector<uint32_t, 16>, 2> activePages;
            radray::array<uint64_t, 2> lastPageKeys{};
            bool preparedItems = true;
            const bool urp = resources.IsUrp();
            const auto processItem = [&](const luciora_gpu_visible_item& item, const TerrainHotSlot& hot, uint32_t layer) {
                if (hasDrawIds && ((logicalLayers | compatLayers) & (1u << layer)) &&
                    cache.DrawIds[size_t(&item - cache.Visible.data())].first_instance == UINT32_MAX) return;
                if (urp) {
                    auto& data = draws.Layers[layer];
                    data.Intrinsic &= meshesData[item.mesh].Layout.Intrinsic;
                    auto& extent = data.OcclusionExtent;
                    if (!(hot.Flags & kTerrainHotFlagFiniteBounds))
                        extent = 0;
                    else if (extent && hot.SectionBoundsAxes != 7) {
                        for (uint32_t axis = 0; axis < 3; ++axis)
                            extent = std::max({extent, 8.f - hot.MinBound[axis], hot.MaxBound[axis] - 8.f});
                    }
                }
                const uint32_t requested = item.element_mask == UINT32_MAX ? uint32_t(hot.FullMask) : item.element_mask;
                if (layer < 2u) {
                    const uint32_t mask = ((compatLayers & (1u << layer)) || (wireframe && layer == Cutout)) ? requested & hot.ValidMask : cache.Layers[layer].Crossing.Capture(item, hot, {instancesData + item.first_instance, item.instance_count});
                    if (!mask) return;
                    draws.Layers[layer].SelectedGroups += std::popcount(mask);
                    ++visibleCounts[layer];
                    uint32_t page = hot.VertexPageId;
                    auto& mesh = state.MeshesBySlot[item.mesh];
                    const TerrainWireframe* wire = nullptr;
                    if (wireframe) {
                        if (!mesh.Layout.CutoutFaces && !mesh.Layout.OriginalQuadGroups.empty()) {
                            std::optional<GeometryRelocation> wireReloc;
                            wire = WireIndices(mesh, requested, *_indices, slot.Frame, slot.Geometry, wireReloc, uploadBytes);
                            if (!wire) {
                                preparedItems = false;
                                return;
                            }
                            if (wireReloc) {
                                for (auto& batch : draws.Layers[LUCIORA_GPU_MATERIAL_TRANSLUCENT].Batches) {
                                    if (batch.IndexBuffer == wireReloc->Source) batch.IndexBuffer = wireReloc->Destination;
                                }
                                ++_layerGeometryVersion[LUCIORA_GPU_MATERIAL_TRANSLUCENT];
                            }
                        }
                    }
                    if (wireframe || (compatLayers & (1u << layer))) {
                        const uint64_t indexPage = wire ? uint64_t(wire->Indices.GetPageIndex()) + 1 : 0;
                        const uint64_t pageKey = (indexPage << 16) | hot.VertexPageId;
                        const auto& active = activePages[layer];
                        // Preserve visible-item order across vertex and index pages.
                        page = !active.empty() && lastPageKeys[layer] == pageKey ? active.back() : uint32_t(active.size());
                        lastPageKeys[layer] = pageKey;
                    }
                    auto& buckets = _fastPageBuckets[layer];
                    if (page >= buckets.size()) buckets.resize(size_t(page) + 1);
                    auto& bucket = buckets[page];
                    if (bucket.Args.empty()) {
                        activePages[layer].push_back(page);
                        bucket.RepSlotId = uint32_t(item.mesh);
                        bucket.WireMask = wire ? requested : 0;
                    }
                    bucket.HasNonZeroFirstInstance |= (item.first_instance != 0u);
                    if (wire) {
                        bucket.Args.push_back({
                            wire->Indices.GetElementCount(),
                            item.instance_count,
                            wire->Indices.GetFirstElement(),
                            int32_t(hot.FirstVertex),
                            item.first_instance,
                        });
                        return;
                    }
                    if (layer == Cutout && !wireframe && !(compatLayers & (1u << Cutout)) && item.instance_count == 1 &&
                        requested == hot.FullMask && mesh.Layout.CutoutFaces && mesh.Layout.FiniteBounds && fracEyeFinite &&
                        _cutoutSpaceReady && !_quadBuffer32 && _quadIndices16 &&
                        AppendFilteredCutout(mesh, item, instancesData[item.first_instance], camBlock, fracEye, slot, bucket.Args, uploadBytes)) return;
                    const TerrainMeshLayout* wideLayout = (hot.Flags & kTerrainHotFlagWideCounts) ? &meshesData[size_t(item.mesh)].Layout : nullptr;
                    EmitHotSlotSolidIndirectArgs(hot, wideLayout, quadBaseFirstIndex, mask, item.first_instance, item.instance_count, bucket.Args);
                } else {
                    const uint32_t mask = requested & uint32_t(hot.ValidMask);
                    if (!mask) return;
                    draws.Layers[2].SelectedGroups += std::popcount(mask);
                    ++visibleCounts[2];
                    const radray::gpu::DrawIndexedIndirectArguments arg{
                        hot.IndexCount,
                        item.instance_count,
                        hot.FirstIndex,
                        int32_t(hot.FirstVertex),
                        item.first_instance,
                    };
                    if (oit) {
                        FastOitBucket* target = nullptr;
                        if (lastOitBucket < _fastOitBuckets.size() &&
                            _fastOitBuckets[lastOitBucket].VertexPageId == hot.VertexPageId &&
                            _fastOitBuckets[lastOitBucket].IndexPageId == hot.IndexPageId) {
                            target = &_fastOitBuckets[lastOitBucket];
                        } else {
                            const uint32_t key = (uint32_t(hot.VertexPageId) << 16) | hot.IndexPageId;
                            const auto [it, inserted] = _oitPageLookup.try_emplace(key, _fastOitBuckets.size());
                            lastOitBucket = it->second;
                            if (inserted) {
                                _fastOitBuckets.push_back({hot.VertexPageId, hot.IndexPageId, uint32_t(item.mesh), false, {}});
                                _fastOitBuckets.back().Args.reserve(256);
                            }
                            target = &_fastOitBuckets[lastOitBucket];
                        }
                        target->HasNonZeroFirstInstance |= (item.first_instance != 0u);
                        target->Args.push_back(arg);
                    } else {
                        const uint64_t sortKey = (uint64_t(item.sort_key) << 32) | (translucentOverride ? 0u : hot.VertexPageId);
                        _fastClassicTranslucent.push_back({sortKey, item.sort_key, uint32_t(item.mesh), hot.VertexPageId, hot.IndexPageId, arg});
                    }
                }
            };

            if (cache.PartitionVersion != _partitionVersion) {
                for (auto& list : cache.LayerItems) list.clear();
                cache.MaxInstanceEnd = 0;
                for (size_t i = 0; i < activeVisible.size(); ++i) {
                    const auto& item = activeVisible[i];
                    if (!item.mesh || item.mesh >= hotCount || !item.instance_count ||
                        uint64_t(item.first_instance) + item.instance_count > instanceCountTotal) {
                        RADRAY_ERR_LOG("Invalid visible mesh or instance range: mesh={} first={} count={}", item.mesh, item.first_instance, item.instance_count);
                        return false;
                    }
                    const auto& hot = hotData[size_t(item.mesh)];
                    if (!(hot.Flags & kTerrainHotFlagActive) || !(hot.Flags & kTerrainHotFlagHasIndices) ||
                        (!item.element_mask && !(f.flags & LUCIORA_GPU_FRAME_TERRAIN_CASTERS)) || (item.element_mask != UINT32_MAX && (item.element_mask & ~uint32_t(hot.FullMask)))) {
                        RADRAY_ERR_LOG("Invalid visible terrain submesh: mesh={} mask={}", item.mesh, item.element_mask);
                        return false;
                    }
                    cache.MaxInstanceEnd = std::max(cache.MaxInstanceEnd, uint64_t(item.first_instance) + item.instance_count);
                    if (!item.element_mask) continue;
                    cache.LayerItems[hot.Layer].push_back(uint32_t(i));
                    if (layerHit[hot.Layer]) continue;
                    processItem(item, hot, hot.Layer);
                }
                cache.PartitionVersion = _partitionVersion;
            } else {
                for (uint32_t layer = 0; layer < 3; ++layer) {
                    if (layerHit[layer]) continue;
                    for (uint32_t idx : cache.LayerItems[layer]) {
                        const auto& item = activeVisible[idx];
                        processItem(item, hotData[size_t(item.mesh)], layer);
                    }
                }
            }

            if (!preparedItems) return false;
            {
                RADRAY_PROFILE_SCOPE_N("Luciora.Terrain.BuildArguments");
                const auto quadBinding = QuadIndices();
                for (uint32_t layer = 0; layer < 2; ++layer) {
                    if (layerHit[layer]) continue;
                    auto& layerData = draws.Layers[layer];
                    size_t totalArgs = 0;
                    const size_t activeBuckets = activePages[layer].size();
                    for (uint32_t page : activePages[layer]) totalArgs += _fastPageBuckets[layer][page].Args.size();
                    if (totalArgs > UINT32_MAX) {
                        RADRAY_ERR_LOG("Terrain indirect argument count overflow");
                        return false;
                    }
                    if (totalArgs) {
                        layerData.IndexedArguments.reserve(totalArgs);
                        layerData.Batches.reserve(activeBuckets);
                        for (uint32_t page : activePages[layer]) {
                            const auto& bucket = _fastPageBuckets[layer][page];
                            const auto& repMesh = meshesData[bucket.RepSlotId];
                            radray::IntrusivePtr<radray::GpuBuffer> indexBuffer = quadBinding.Buffer;
                            uint32_t indexStride = quadBinding.IndexStride;
                            if (bucket.WireMask) {
                                for (const auto& wire : repMesh.Wireframes) {
                                    if (wire.Mask == bucket.WireMask) {
                                        indexBuffer = wire.Indices.GetGpuBuffer();
                                        indexStride = wire.Indices.GetStride();
                                        break;
                                    }
                                }
                            }
                            const uint32_t firstArg = uint32_t(layerData.IndexedArguments.size());
                            layerData.IndexedArguments.insert(layerData.IndexedArguments.end(), bucket.Args.begin(), bucket.Args.end());
                            layerData.Batches.push_back({
                                .VertexBuffer = repMesh.Geometry.GetGpuBuffer(),
                                .IndexBuffer = std::move(indexBuffer),
                                .VertexStride = repMesh.Geometry.GetStride(),
                                .IndexStride = indexStride,
                                .FirstArgument = firstArg,
                                .ArgumentCount = uint32_t(bucket.Args.size()),
                                .HasNonZeroFirstInstance = bucket.HasNonZeroFirstInstance,
                            });
                        }
                    }
                    layerData.RecordCount = uint32_t(layerData.IndexedArguments.size());
                    auto& cached = cache.Layers[layer];
                    cached.GeometryVersion = _layerGeometryVersion[layer];
                    cached.VisibleCount = visibleCounts[layer];
                    cached.Valid = true;
                }

                if (!layerHit[2]) {
                    auto& layerData = draws.Layers[2];
                    if (oit) {
                        size_t totalArgs = 0;
                        for (const auto& bucket : _fastOitBuckets) totalArgs += bucket.Args.size();
                        if (totalArgs > UINT32_MAX) {
                            RADRAY_ERR_LOG("Terrain indirect argument count overflow");
                            return false;
                        }
                        if (totalArgs) {
                            const size_t batchCount = _fastOitBuckets.size();
                            layerData.IndexedArguments.reserve(totalArgs);
                            layerData.Batches.reserve(batchCount);
                            for (size_t b = 0; b < batchCount; ++b) {
                                const auto& bucket = _fastOitBuckets[b];
                                const auto& repMesh = meshesData[bucket.RepSlotId];
                                const uint32_t firstArg = uint32_t(layerData.IndexedArguments.size());
                                layerData.IndexedArguments.insert(layerData.IndexedArguments.end(), bucket.Args.begin(), bucket.Args.end());
                                layerData.Batches.push_back({
                                    .VertexBuffer = repMesh.Geometry.GetGpuBuffer(),
                                    .IndexBuffer = repMesh.Indices.GetGpuBuffer(),
                                    .VertexStride = repMesh.Geometry.GetStride(),
                                    .IndexStride = repMesh.Indices.GetStride(),
                                    .FirstArgument = firstArg,
                                    .ArgumentCount = uint32_t(bucket.Args.size()),
                                    .HasNonZeroFirstInstance = bucket.HasNonZeroFirstInstance,
                                });
                            }
                        }
                    } else if (!_fastClassicTranslucent.empty()) {
                        if (_fastClassicTranslucent.size() >= 2) {
                            bool strictlyDescending = true;
                            for (size_t i = 1; i < _fastClassicTranslucent.size(); ++i) {
                                if (_fastClassicTranslucent[i - 1].RawSortKey <= _fastClassicTranslucent[i].RawSortKey) {
                                    strictlyDescending = false;
                                    break;
                                }
                            }
                            if (strictlyDescending) std::reverse(_fastClassicTranslucent.begin(), _fastClassicTranslucent.end());
                            bool sorted = true;
                            for (size_t i = 1; i < _fastClassicTranslucent.size(); ++i) {
                                if (_fastClassicTranslucent[i - 1].SortKey > _fastClassicTranslucent[i].SortKey) {
                                    sorted = false;
                                    break;
                                }
                            }
                            if (!sorted) {
                                RADRAY_PROFILE_SCOPE_N("Luciora.Terrain.Sort");
                                std::stable_sort(
                                    _fastClassicTranslucent.begin(),
                                    _fastClassicTranslucent.end(),
                                    [](const FastClassicTranslucentItem& a, const FastClassicTranslucentItem& b) noexcept {
                                        return a.SortKey < b.SortKey;
                                    });
                            }
                        }
                        if (!translucentOverride) classicReordered = GroupDisjointClassicItems(activeInstances, f);
                        if (_fastClassicTranslucent.size() > UINT32_MAX) {
                            RADRAY_ERR_LOG("Terrain indirect argument count overflow");
                            return false;
                        }
                        layerData.IndexedArguments.reserve(_fastClassicTranslucent.size());
                        uint16_t prevVPage = UINT16_MAX;
                        uint16_t prevIPage = UINT16_MAX;
                        for (const auto& item : _fastClassicTranslucent) {
                            const uint32_t argIdx = uint32_t(layerData.IndexedArguments.size());
                            layerData.IndexedArguments.push_back(item.Arg);
                            if (!layerData.Batches.empty() && item.VertexPageId == prevVPage && item.IndexPageId == prevIPage) {
                                auto& batch = layerData.Batches.back();
                                ++batch.ArgumentCount;
                                batch.HasNonZeroFirstInstance |= (item.Arg.FirstInstance != 0u);
                            } else {
                                const auto& repMesh = meshesData[item.SlotId];
                                layerData.Batches.push_back({
                                    .VertexBuffer = repMesh.Geometry.GetGpuBuffer(),
                                    .IndexBuffer = repMesh.Indices.GetGpuBuffer(),
                                    .VertexStride = repMesh.Geometry.GetStride(),
                                    .IndexStride = repMesh.Indices.GetStride(),
                                    .FirstArgument = argIdx,
                                    .ArgumentCount = 1u,
                                    .HasNonZeroFirstInstance = (item.Arg.FirstInstance != 0u),
                                });
                                prevVPage = item.VertexPageId;
                                prevIPage = item.IndexPageId;
                            }
                        }
                    }
                    layerData.RecordCount = uint32_t(layerData.IndexedArguments.size());
                    auto& layer2Cache = cache.Layers[2];
                    layer2Cache.GeometryVersion = _layerGeometryVersion[2];
                    layer2Cache.Crossing = {};
                    layer2Cache.VisibleCount = visibleCounts[2];
                    layer2Cache.Valid = true;
                    layer2Cache.ClassicReordered = classicReordered;
                    if (classicReordered) {
                        layer2Cache.ClassicCameraBlock = {f.camera_block[0], f.camera_block[1], f.camera_block[2]};
                        std::copy_n(f.camera_fraction, 3, layer2Cache.ClassicCameraFraction.begin());
                        std::copy_n(f.view, 16, layer2Cache.ClassicView.begin());
                        std::copy_n(f.projection, 16, layer2Cache.ClassicProjection.begin());
                    }
                }
            }
        }

        draws.TotalIndirectArguments = 0;
        draws.HasAnyDraws = false;
        for (uint32_t layer = 0; layer < 3; ++layer) {
            auto& layerData = draws.Layers[layer];
            if (layerData.RecordCount) {
                if (layerData.RecordCount > UINT32_MAX - draws.TotalIndirectArguments) {
                    RADRAY_ERR_LOG("Terrain indirect argument count overflow");
                    return false;
                }
                layerData.IndirectSize = uint64_t(layerData.RecordCount) * sizeof(radray::gpu::DrawIndexedIndirectArguments);
                draws.TotalIndirectArguments += layerData.RecordCount;
                draws.HasAnyDraws = true;
            }
            totalBuiltRecords += layerData.RecordCount;
            totalBuiltBatches += layerData.Batches.size();
        }

        cache.Epoch = f.epoch;
        if (!pooled && !cache.InstanceBuffer.Prepare(
                           _device.GetDevice(),
                           instancesIdentical,
                           frame.Instances.size_bytes(),
                           radray::gpu::BufferUse::Vertex,
                           frame.PersistentInstances,
                           frame.UploadInstances,
                           draws.HasAnyDraws)) {
            return false;
        }
        if (slot.UseIndirect) {
            for (uint32_t layer = 0; layer < 3; ++layer) {
                auto bytes = draws.Layers[layer].IndirectSize;
                if (!cache.ArgumentBuffers[layer].Prepare(
                        _device.GetDevice(),
                        layerHit[layer],
                        bytes,
                        radray::gpu::BufferUse::Indirect,
                        frame.PersistentIndirect[layer],
                        frame.UploadIndirect[layer])) {
                    return false;
                }
                if (!frame.PersistentIndirect[layer] || frame.UploadIndirect[layer]) uploadedIndirectBytes += bytes;
            }
        }
    }

    if (resources.UsesShadowMap() && !wireframe && !activeVisible.empty()) GatherShadowCasters(slot, frame);
    frame.HasTranslucent = draws.Layers[LUCIORA_GPU_MATERIAL_TRANSLUCENT].RecordCount != 0;
    for (uint32_t layer = 0; layer < 3; ++layer) {
        if ((logicalLayers & (1u << layer)) && draws.Layers[layer].RecordCount && !BuildLogicalInputs(layer, slot, frame)) return false;
    }
    RADRAY_PROFILE_PLOT("Luciora.Visible.Solid", double(visibleCounts[0]));
    RADRAY_PROFILE_PLOT("Luciora.Visible.Cutout", double(visibleCounts[1]));
    RADRAY_PROFILE_PLOT("Luciora.Visible.Translucent", double(visibleCounts[2]));
    RADRAY_PROFILE_PLOT("Luciora.Terrain.ArgumentBytes", double(uint64_t(draws.TotalIndirectArguments) * sizeof(radray::gpu::DrawIndexedIndirectArguments)));
    RADRAY_PROFILE_PLOT("Luciora.Terrain.UploadedArgumentBytes", double(uploadedIndirectBytes));
    RADRAY_PROFILE_PLOT("Luciora.Terrain.BuiltRecords", double(totalBuiltRecords));
    RADRAY_PROFILE_PLOT("Luciora.Terrain.BuiltBatches", double(totalBuiltBatches));
    RADRAY_PROFILE_PLOT("Luciora.Terrain.OitParameterBuilds", double(frame.HasTranslucent && oit ? 1 : 0));
#ifdef RADRAY_ENABLE_PROFILER
    RADRAY_PROFILE_PLOT("Luciora.Terrain.Cache.Visible.Hits", double(visibleCacheHits));
    RADRAY_PROFILE_PLOT("Luciora.Terrain.Cache.Visible.Misses", double(visibleCacheMisses));
    RADRAY_PROFILE_PLOT("Luciora.Terrain.Cache.Origins.Hits", double(originsCacheHits));
    RADRAY_PROFILE_PLOT("Luciora.Terrain.Cache.Origins.Misses", double(originsCacheMisses));
    RADRAY_PROFILE_PLOT("Luciora.Terrain.Cache.Instances.Hits", double(instancesCacheHits));
    RADRAY_PROFILE_PLOT("Luciora.Terrain.Cache.Instances.Misses", double(instancesCacheMisses));
    RADRAY_PROFILE_PLOT("Luciora.Terrain.Cache.LayerMiss.Cold", double(layerColdMisses));
    RADRAY_PROFILE_PLOT("Luciora.Terrain.Cache.LayerMiss.Policy", double(layerPolicyMisses));
    RADRAY_PROFILE_PLOT("Luciora.Terrain.Cache.LayerMiss.Visible", double(layerVisibleMisses));
    RADRAY_PROFILE_PLOT("Luciora.Terrain.Cache.LayerMiss.Partition", double(layerPartitionMisses));
    RADRAY_PROFILE_PLOT("Luciora.Terrain.Cache.LayerMiss.Input", double(layerInputMisses));
    RADRAY_PROFILE_PLOT("Luciora.Terrain.Cache.LayerMiss.Uninitialized", double(layerInvalidMisses));
    RADRAY_PROFILE_PLOT("Luciora.Terrain.Cache.LayerMiss.Geometry", double(layerGeometryMisses));
    RADRAY_PROFILE_PLOT("Luciora.Terrain.Cache.LayerMiss.Camera", double(layerCameraMisses));
    const radray::array<const char*, 3> cacheHitNames{
        "Luciora.Terrain.Cache.Solid.Hits", "Luciora.Terrain.Cache.Cutout.Hits", "Luciora.Terrain.Cache.Translucent.Hits"};
    const radray::array<const char*, 3> cacheMissNames{
        "Luciora.Terrain.Cache.Solid.Misses", "Luciora.Terrain.Cache.Cutout.Misses", "Luciora.Terrain.Cache.Translucent.Misses"};
    for (size_t layer = 0; layer < 3; ++layer) {
        RADRAY_PROFILE_PLOT(cacheHitNames[layer], double(layerCacheHits[layer]));
        RADRAY_PROFILE_PLOT(cacheMissNames[layer], double(layerCacheMisses[layer]));
    }
    const radray::array<const char*, 3> groups{"Luciora.Terrain.Solid.SelectedGroups", "Luciora.Terrain.Cutout.SelectedGroups", "Luciora.Terrain.Translucent.SelectedGroups"};
    const radray::array<const char*, 3> records{"Luciora.Terrain.Solid.Records", "Luciora.Terrain.Cutout.Records", "Luciora.Terrain.Translucent.Records"};
    const radray::array<const char*, 3> batches{"Luciora.Terrain.Solid.Batches", "Luciora.Terrain.Cutout.Batches", "Luciora.Terrain.Translucent.Batches"};
    for (size_t layer = 0; layer < 3; ++layer) {
        RADRAY_PROFILE_PLOT(groups[layer], double(draws.Layers[layer].SelectedGroups));
        RADRAY_PROFILE_PLOT(records[layer], double(draws.Layers[layer].RecordCount));
        RADRAY_PROFILE_PLOT(batches[layer], double(draws.Layers[layer].Batches.size()));
    }
#endif
    RADRAY_PROFILE_PLOT("Luciora.Geometry.CutoutFilteredIndexBytes", double(_filteredIndicesBytes));
    RADRAY_PROFILE_PLOT("Luciora.Geometry.CutoutCompactBytes", double(_compactCutoutBytes));
    RADRAY_PROFILE_PLOT("Luciora.Geometry.CutoutVertexBytes", double(_cutoutVertexBytes));
    RADRAY_PROFILE_PLOT("Luciora.Resident.Meshes", double(state.ResidentMeshCount));
    RADRAY_PROFILE_PLOT("Luciora.Geometry.VertexPages", double(_vertices->GetPageCount() + _translucentVertices->GetPageCount() + (_compactVertices ? _compactVertices->GetPageCount() : 0)));
    RADRAY_PROFILE_PLOT("Luciora.Geometry.IndexPages", double(_indices->GetPageCount() + (_narrowIndices ? _narrowIndices->GetPageCount() : 0) + (_quadBuffer32 ? 1u : 0u) + (_compactQuadPool ? _compactQuadPool->GetPageCount() : 0)));
#ifdef RADRAY_ENABLE_PROFILER
    if (++_geometrySampleFrames == 120) {
        _geometrySampleFrames = 0;
        const uint64_t vertexReserved = _vertices->GetCapacityBytes() + _translucentVertices->GetCapacityBytes() + (_compactVertices ? _compactVertices->GetCapacityBytes() : 0);
        const uint64_t quad32Bytes = _quadBuffer32 ? _quadBuffer32->GetDesc().Size : 0u;
        const uint64_t indexReserved = _indices->GetCapacityBytes() + (_narrowIndices ? _narrowIndices->GetCapacityBytes() : 0) + quad32Bytes + (_compactQuadPool ? _compactQuadPool->GetCapacityBytes() : 0);
        uint64_t sparseCapacity = 0, sparseLive = 0;
        for (const auto* pool : {_vertices.get(), _compactVertices.get()}) {
            if (!pool) continue;
            const uint32_t stride = pool == _vertices.get() ? 28u : 24u;
            for (uint32_t page = 0; page < pool->GetPageSlots(); ++page) {
                const auto used = pool->GetPageUsedElements(page), capacity = pool->GetPageCapacityElements(page);
                if (used && used <= capacity / 8) {
                    sparseCapacity += uint64_t(capacity) * stride;
                    sparseLive += uint64_t(used) * stride;
                }
            }
        }
        RADRAY_PROFILE_PLOT("Luciora.Geometry.SparseVertexPageCapacity", double(sparseCapacity));
        RADRAY_PROFILE_PLOT("Luciora.Geometry.SparseVertexPageUsed", double(sparseLive));
        RADRAY_PROFILE_PLOT("Luciora.Geometry.EvacuatedBytes", double(_evacuatedBytes));
        const auto vertexFree = _vertices->GetFreeBytes() + _translucentVertices->GetFreeBytes() + (_compactVertices ? _compactVertices->GetFreeBytes() : 0);
        const auto indexFree = _indices->GetFreeBytes() + (_narrowIndices ? _narrowIndices->GetFreeBytes() : 0) + (_compactQuadPool ? _compactQuadPool->GetFreeBytes() : 0);
        RADRAY_PROFILE_PLOT("Luciora.Geometry.CompactPositionBytes", double(_compactVertices ? _compactVertices->GetAllocatedBytes() : 0));
        RADRAY_PROFILE_PLOT("Luciora.Geometry.NarrowSortedBytes", double(_narrowIndices ? _narrowIndices->GetAllocatedBytes() : 0));
        RADRAY_PROFILE_PLOT("Luciora.Geometry.VertexReservedBytes", double(vertexReserved));
        RADRAY_PROFILE_PLOT("Luciora.Geometry.IndexReservedBytes", double(indexReserved));
        RADRAY_PROFILE_PLOT("Luciora.Geometry.VertexFreeBytes", double(vertexFree));
        RADRAY_PROFILE_PLOT("Luciora.Geometry.IndexFreeBytes", double(indexFree));
        RADRAY_PROFILE_PLOT("Luciora.Geometry.VertexAllocatedBytes", double(vertexReserved - vertexFree));
        RADRAY_PROFILE_PLOT("Luciora.Geometry.IndexAllocatedBytes", double(indexReserved - indexFree));
    }
#endif
#ifdef RADRAY_ENABLE_PROFILER
    if (_retired) {
        uint64_t retiring = 0;
        for (const auto& allocation : _retired->Vertices) retiring += allocation.GetByteSize();
        for (const auto& allocation : _retired->Indices) retiring += allocation.GetByteSize();
        for (const auto& buffer : _retired->Buffers) {
            if (buffer) retiring += buffer->GetDesc().Size;
        }
        RADRAY_PROFILE_PLOT("Luciora.Geometry.RetiringBytes", double(retiring));
    }
#endif
    RADRAY_PROFILE_PLOT("Luciora.Uploads.Bytes", double(uploadBytes));
    return true;
}

void TerrainResidency::Reset() noexcept try {
    _state.MeshesBySlot.clear();
    _hotSlots.clear();
    _state.ResidentMeshCount = 0;
    _state.Epoch = 0;
    _state.WireframeActive = false;
    _views.clear();
    _changedSlotsScratch.clear();
    for (auto& layerBuckets : _fastPageBuckets) layerBuckets.clear();
    _fastOitBuckets.clear();
    _fastClassicTranslucent.clear();
    _classicBounds.clear();
    _classicBoundsState.clear();
    _quietShrinkFrames = 0;
    _quadIndices16.Reset();
    _quadBuffer32 = {};
    _quadIndexCount32 = 0;
    _quadVertexCapacity = 0;
    _filteredIndicesBytes = _compactCutoutBytes = _cutoutVertexBytes = 0;
    _cutoutSpaceReady = _retireQuadSpace = false;
} catch (...) {
    AbortUnexpectedException("TerrainResidency::Reset");
}

uint64_t TerrainResidency::ResidentBytes() const noexcept {
    uint64_t bytes = QuadIndices().GetByteSize();
    for (const auto& mesh : _state.MeshesBySlot) {
        if (!mesh.Active) continue;
        bytes += mesh.Geometry.GetByteSize();
        if (mesh.Indices) bytes += mesh.Indices.GetByteSize();
        for (const auto& wire : mesh.Wireframes) bytes += wire.Indices.GetByteSize();
    }
    return bytes;
}

void TerrainResidency::MeasureGeometry(luciora_gpu_frame_metrics& metrics) const noexcept {
    const uint64_t quad32Bytes = _quadBuffer32 ? _quadBuffer32->GetDesc().Size : 0u;
    metrics.vertex_capacity = (_packedVertices ? _packedVertices->GetCapacityBytes() : 0) + _vertices->GetCapacityBytes() + _translucentVertices->GetCapacityBytes() + (_compactVertices ? _compactVertices->GetCapacityBytes() : 0);
    metrics.index_capacity = _indices->GetCapacityBytes() + (_narrowIndices ? _narrowIndices->GetCapacityBytes() : 0) + quad32Bytes + (_compactQuadPool ? _compactQuadPool->GetCapacityBytes() : 0);
    metrics.geometry_allocated = (_packedVertices ? _packedVertices->GetAllocatedBytes() : 0) + _vertices->GetAllocatedBytes() + _translucentVertices->GetAllocatedBytes() + (_compactVertices ? _compactVertices->GetAllocatedBytes() : 0) +
                                 _indices->GetAllocatedBytes() + (_narrowIndices ? _narrowIndices->GetAllocatedBytes() : 0) + quad32Bytes + (_compactQuadPool ? _compactQuadPool->GetAllocatedBytes() : 0);
}
}  // namespace luciora
