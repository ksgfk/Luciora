#include "core/visible_scene.h"
#include "core/terrain_packer.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>

namespace luciora {
namespace {
constexpr uint32_t kMaxId = 1u << 20;
constexpr auto kMaxOffset = std::numeric_limits<uint32_t>::max();

uint64_t NextVisibleSceneId() noexcept {
    static std::atomic<uint64_t> nextId{1u};
    return nextId.fetch_add(1u, std::memory_order_relaxed);
}

template <class BoxVector>
void DeduplicateDirtyBoxes(BoxVector& boxes) noexcept {
    if (boxes.size() <= 1u) return;
    std::sort(boxes.begin(), boxes.end(), [](const DirtySectionBox& a, const DirtySectionBox& b) noexcept {
        for (unsigned axis = 0u; axis < 3u; ++axis) {
            if (a.Origin[axis] != b.Origin[axis]) return a.Origin[axis] < b.Origin[axis];
        }
        return false;
    });
    size_t write = 0u;
    for (size_t read = 1u; read < boxes.size(); ++read) {
        const auto& cur = boxes[read];
        auto& dst = boxes[write];
        if (dst.Origin[0] == cur.Origin[0] && dst.Origin[1] == cur.Origin[1] && dst.Origin[2] == cur.Origin[2]) {
            dst.Flags |= cur.Flags;
            for (unsigned axis = 0u; axis < 3u; ++axis) {
                dst.MinLocal[axis] = std::min(dst.MinLocal[axis], cur.MinLocal[axis]);
                dst.MaxLocal[axis] = std::max(dst.MaxLocal[axis], cur.MaxLocal[axis]);
            }
        } else {
            boxes[++write] = cur;
        }
    }
    boxes.resize(write + 1u);
}

// Each nonempty physical span contributes a nonzero three-bit facing code.
uint32_t PhysicalOrder(const luciora_terrain_layer_desc& layer) noexcept {
    uint32_t order = 0;
    uint32_t cursor = 0;
    for (uint32_t i = 0; i < LUCIORA_BUCKET_COUNT && cursor < layer.face_count; ++i) {
        for (uint32_t j = 0; j < LUCIORA_BUCKET_COUNT; ++j) {
            const auto range = layer.buckets[j];
            if (range.quad_count && range.start_quad == cursor) {
                order |= (j + 1) << (i * 3);
                cursor += range.quad_count;
                break;
            }
        }
    }
    return order;
}
bool ValidBounds(const float (&lo)[3], const float (&hi)[3]) noexcept {
    for (unsigned i = 0; i < 3; ++i) {
        if (!std::isfinite(lo[i]) || !std::isfinite(hi[i]) || lo[i] > hi[i]) return false;
    }
    return true;
}

bool ValidSection(const luciora_terrain_section_desc& section, const TerrainResourceValidator* resources) noexcept {
    if (!section.section_id || section.section_id > kMaxId || section.struct_size != sizeof(section) ||
        !section.layer_count || section.layer_count > LUCIORA_LAYER_COUNT ||
        !ValidBounds(section.min_xyz, section.max_xyz)) {
        return false;
    }
    uint32_t usedLayers = 0u;
    for (uint32_t i = 0; i < section.layer_count; ++i) {
        const auto& layer = section.layers[i];
        if (!ValidTerrainLayerDesc(layer) || (usedLayers & (1u << layer.layer)) != 0u) return false;
        usedLayers |= 1u << layer.layer;
        if (resources && resources->CheckSlice) {
            if (!resources->CheckSlice(resources->UserData, layer.heap_resource_id, layer.byte_offset, layer.byte_size, false)) {
                return false;
            }
            if (layer.index_resource_id &&
                !resources->CheckSlice(resources->UserData, layer.index_resource_id, layer.index_byte_offset, layer.index_byte_size, true)) {
                return false;
            }
        }
    }
    return true;
}

bool LiveSectionResources(const luciora_terrain_section_desc& section, const TerrainResourceValidator* resources) noexcept {
    if (!resources || !resources->CheckLive) return true;
    for (uint32_t i = 0; i < section.layer_count; ++i) {
        const auto& layer = section.layers[i];
        if (!resources->CheckLive(resources->UserData, layer.heap_resource_id, false)) return false;
        if (layer.index_resource_id && !resources->CheckLive(resources->UserData, layer.index_resource_id, true)) {
            return false;
        }
    }
    return true;
}

DirtySectionBox MakeDirtyBox(const luciora_terrain_section_desc& desc, uint32_t flags) noexcept {
    return {
        {desc.origin[0], desc.origin[1], desc.origin[2]},
        flags,
        {std::min(0.0f, desc.min_xyz[0]), std::min(0.0f, desc.min_xyz[1]), std::min(0.0f, desc.min_xyz[2])},
        {std::max(16.0f, desc.max_xyz[0]), std::max(16.0f, desc.max_xyz[1]), std::max(16.0f, desc.max_xyz[2])}};
}

constexpr bool IsTitanClusterLayer(const luciora_terrain_layer_desc& layer) noexcept {
    return layer.layer != LUCIORA_TRANSLUCENT && layer.format == LUCIORA_TERRAIN_TITAN_CLUSTER_SOA;
}

// Matches TitanCull's quantized AABB pad (1/1024) + optical-center float tolerance (1e-4)
// so CPU section bucket pre-filtering is strictly conservative relative to GPU cluster culling.
constexpr double kBackfaceMaskTolerance = 1.0 / 1024.0 + 1.0e-4;

uint32_t MaskWithEyeOffset(
    const luciora_terrain_section_desc& section,
    const luciora_world_view_desc& view,
    const float (&eyeOffset)[3],
    double eps) noexcept {
    uint32_t mask = 64;
    for (unsigned axis = 0; axis < 3; ++axis) {
        const double position =
            double(view.camera_block[axis]) - section.origin[axis] + view.camera_fraction[axis] + double(eyeOffset[axis]);
        mask |= uint32_t(position + eps >= section.min_xyz[axis]) << (axis * 2);
        mask |= uint32_t(position - eps <= section.max_xyz[axis]) << (axis * 2 + 1);
    }
    return mask;
}

template <class RefEntry>
void AddResourceRef(std::vector<RefEntry>& table, luciora_resource_id id) {
    if (table.empty() || table.back().Id < id) {
        table.push_back({id, 1u});
        return;
    }
    auto it = std::lower_bound(
        table.begin(), table.end(), id,
        [](const RefEntry& entry, luciora_resource_id key) noexcept { return entry.Id < key; });
    if (it != table.end() && it->Id == id) {
        ++it->RefCount;
    } else {
        table.insert(it, {id, 1u});
    }
}

template <class RefEntry>
void RemoveResourceRef(std::vector<RefEntry>& table, luciora_resource_id id) noexcept {
    auto it = std::lower_bound(
        table.begin(), table.end(), id,
        [](const RefEntry& entry, luciora_resource_id key) noexcept { return entry.Id < key; });
    if (it != table.end() && it->Id == id && it->RefCount > 0u) {
        --it->RefCount;
    }
}

template <class RefEntry>
void AddSectionResources(
    const luciora_terrain_section_desc& section,
    std::vector<RefEntry>& texelHeaps,
    std::vector<RefEntry>& indexHeaps,
    std::vector<RefEntry>& titanHeaps) {
    for (uint32_t i = 0u; i < section.layer_count; ++i) {
        const auto& layer = section.layers[i];
        AddResourceRef(texelHeaps, layer.heap_resource_id);
        if (layer.index_resource_id) {
            AddResourceRef(indexHeaps, layer.index_resource_id);
        }
        if (IsTitanClusterLayer(layer)) {
            AddResourceRef(titanHeaps, layer.heap_resource_id);
        }
    }
}

template <class RefEntry>
void RemoveSectionResources(
    const luciora_terrain_section_desc& section,
    std::vector<RefEntry>& texelHeaps,
    std::vector<RefEntry>& indexHeaps,
    std::vector<RefEntry>& titanHeaps) noexcept {
    for (uint32_t i = 0u; i < section.layer_count; ++i) {
        const auto& layer = section.layers[i];
        RemoveResourceRef(texelHeaps, layer.heap_resource_id);
        if (layer.index_resource_id) {
            RemoveResourceRef(indexHeaps, layer.index_resource_id);
        }
        if (IsTitanClusterLayer(layer)) {
            RemoveResourceRef(titanHeaps, layer.heap_resource_id);
        }
    }
}

template <class RefEntry>
void CompactResourceRefs(std::vector<RefEntry>& table) noexcept {
    std::erase_if(table, [](const RefEntry& entry) noexcept { return entry.RefCount == 0u; });
}
}  // namespace

luciora_world_view_desc DepthView(luciora_world_view_desc view, uint32_t quarterTurns) noexcept {
    for (uint32_t turn = 0; turn < quarterTurns % 4; ++turn) {
        for (int i = 0; i < 4; ++i) {
            // Rotate the view columns and the corresponding inverse rows.
            const float x = view.view_rotation[i];
            view.view_rotation[i] = view.view_rotation[8 + i];
            view.view_rotation[8 + i] = -x;
            const float inverseX = view.inv_view_rotation[4 * i];
            view.inv_view_rotation[4 * i] = view.inv_view_rotation[4 * i + 2];
            view.inv_view_rotation[4 * i + 2] = -inverseX;
        }
    }
    return view;
}

Frustum Frustum::From(const luciora_world_view_desc& view) noexcept {
    float rows[4][4]{};
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x)
            for (int i = 0; i < 4; ++i)
                rows[y][x] += view.projection[i * 4 + y] * view.view_rotation[x * 4 + i];
    Frustum result{};
    // Clip ranges are [-w,w] for x/y and [0,w] for z, including reverse-Z.
    for (int axis = 0; axis < 3; ++axis)
        for (int j = 0; j < 4; ++j) {
            result.Planes[axis * 2][j] = rows[axis][j] + (axis == 2 ? 0.0f : rows[3][j]);
            result.Planes[axis * 2 + 1][j] = rows[3][j] - rows[axis][j];
        }
    return result;
}

void Frustum::Cull(std::span<const FrustumBlock> blocks, std::span<uint32_t> outside) const noexcept {
    for (const auto& block : blocks) {
        std::array<uint32_t, FrustumBlock::kWidth> mask{};
        for (const auto& plane : Planes) {
            const auto& x = plane[0] < 0 ? block.Min[0] : block.Max[0];
            const auto& y = plane[1] < 0 ? block.Min[1] : block.Max[1];
            const auto& z = plane[2] < 0 ? block.Min[2] : block.Max[2];
            for (size_t i = 0; i < mask.size(); ++i) {
                const float distance = plane[3] + plane[0] * x[i] + plane[1] * y[i] + plane[2] * z[i];
                mask[i] |= uint32_t(distance < -0.001f);
            }
        }
        const auto n = std::min(mask.size(), outside.size());
        std::copy_n(mask.data(), n, outside.data());
        outside = outside.subspan(n);
    }
}

bool Frustum::Intersects(const luciora_terrain_section_desc& section, const luciora_world_view_desc& view) const noexcept {
    for (const auto& plane : Planes) {
        float d = plane[3];
        for (int axis = 0; axis < 3; ++axis) {
            const float origin = float(int64_t(section.origin[axis]) - view.camera_block[axis]) - view.camera_fraction[axis];
            d += plane[axis] * (origin + (plane[axis] >= 0 ? section.max_xyz[axis] : section.min_xyz[axis]));
        }
        if (d < -0.001f) return false;
    }
    return true;
}

bool ComputeBackfaceEyeOffset(const luciora_world_view_desc& view, float (&outEye)[3]) noexcept {
    outEye[0] = 0.0f;
    outEye[1] = 0.0f;
    outEye[2] = 0.0f;
    double m[4][4]{};
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            double sum = 0.0;
            for (int k = 0; k < 4; ++k) {
                sum += double(view.projection[k * 4 + r]) * double(view.view_rotation[c * 4 + k]);
            }
            if (!std::isfinite(sum)) return false;
            m[r][c] = sum;
        }
    }
    // Extract [A | b] from rows (0, 1, 3) corresponding to (clip.x, clip.y, clip.w).
    // Standard right-handed view + Reverse-Z perspective (FrontFace::CW, clip.w = -z_view) has det(A) < 0;
    // orthographic projections have row 3 = (0, 0, 0, 1) so det(A) == 0 and disable optical-center backface culling.
    const double a00 = m[0][0], a01 = m[0][1], a02 = m[0][2], b0 = m[0][3];
    const double a10 = m[1][0], a11 = m[1][1], a12 = m[1][2], b1 = m[1][3];
    const double a20 = m[3][0], a21 = m[3][1], a22 = m[3][2], b2 = m[3][3];

    const double c00 = a11 * a22 - a12 * a21;
    const double c01 = a12 * a20 - a10 * a22;
    const double c02 = a10 * a21 - a11 * a20;
    const double det = a00 * c00 + a01 * c01 + a02 * c02;
    if (!std::isfinite(det) || det >= -1.0e-8) {
        return false;
    }
    const double c10 = a21 * a02 - a22 * a01;
    const double c11 = a22 * a00 - a20 * a02;
    const double c12 = a20 * a01 - a21 * a00;
    const double c20 = a01 * a12 - a02 * a11;
    const double c21 = a02 * a10 - a00 * a12;
    const double c22 = a00 * a11 - a01 * a10;

    const double invDet = -1.0 / det;
    const double ex = (c00 * b0 + c10 * b1 + c20 * b2) * invDet;
    const double ey = (c01 * b0 + c11 * b1 + c21 * b2) * invDet;
    const double ez = (c02 * b0 + c12 * b1 + c22 * b2) * invDet;
    if (!std::isfinite(ex) || !std::isfinite(ey) || !std::isfinite(ez) ||
        std::abs(ex) > 1.0e6 || std::abs(ey) > 1.0e6 || std::abs(ez) > 1.0e6) {
        return false;
    }
    outEye[0] = static_cast<float>(ex);
    outEye[1] = static_cast<float>(ey);
    outEye[2] = static_cast<float>(ez);
    return true;
}

VisibleScene::VisibleScene() noexcept
    : _sceneId(NextVisibleSceneId()) {}

uint32_t VisibleScene::Mask(const luciora_terrain_section_desc& section, const luciora_world_view_desc& view) noexcept {
    float eyeOffset[3]{};
    const bool validEye = ComputeBackfaceEyeOffset(view, eyeOffset);
    return MaskWithEyeOffset(section, view, eyeOffset, validEye ? kBackfaceMaskTolerance : 0.0);
}

bool VisibleScene::Apply(uint64_t epoch, const luciora_world_view_desc& view, std::span<const uint32_t> removed,
                         std::span<const luciora_terrain_section_desc> updates, std::span<const uint32_t> visible,
                         const TerrainResourceValidator* resources) {
    if (!epoch || view.struct_size != sizeof(view) || removed.size() > kMaxId || updates.size() > kMaxId ||
        visible.size() > kMaxId) {
        return false;
    }
    const bool sameEpoch = epoch == _epoch;
    size_t maxId = (sameEpoch && !_sections.empty()) ? (_sections.size() - 1u) : 0u;
    for (const auto id : removed) {
        if (!sameEpoch || !id || id >= _sections.size() || !_sections[id].Desc.layer_count) return false;
    }
    for (const auto& section : updates) {
        if (!ValidSection(section, resources)) return false;
        maxId = std::max(maxId, size_t(section.section_id));
    }
    const size_t stampSize = maxId + 1u;
    if (_removeStamp.size() < stampSize) {
        _removeStamp.resize(stampSize, 0u);
        _upsertStamp.resize(stampSize, 0u);
        _visibleStamp.resize(stampSize, 0u);
    }
    const uint64_t visit = ++_visit;
    for (const auto id : removed) {
        if (_removeStamp[id] == visit) return false;
        _removeStamp[id] = visit;
    }
    for (const auto& section : updates) {
        if (_upsertStamp[section.section_id] == visit) return false;
        _upsertStamp[section.section_id] = visit;
    }
    for (const auto id : visible) {
        if (!id || id > maxId || _visibleStamp[id] == visit) return false;
        _visibleStamp[id] = visit;
        if (_upsertStamp[id] == visit) continue;
        if (!sameEpoch || id >= _sections.size() || !_sections[id].Desc.layer_count || _removeStamp[id] == visit) {
            return false;
        }
        if ((!resources || !resources->CheckResident360) && !LiveSectionResources(_sections[id].Desc, resources)) {
            return false;
        }
    }

    const bool residencyMutated = !sameEpoch || !removed.empty() || !updates.empty();
    if (residencyMutated) {
        if (sameEpoch) {
            _scratchTexelHeaps = _residentTexelHeaps;
            _scratchIndexHeaps = _residentIndexHeaps;
            _scratchTitanHeaps = _residentTitanHeaps;
            for (const auto id : removed) {
                RemoveSectionResources(_sections[id].Desc, _scratchTexelHeaps, _scratchIndexHeaps, _scratchTitanHeaps);
            }
            for (const auto& section : updates) {
                if (section.section_id < _sections.size() && _sections[section.section_id].Desc.layer_count &&
                    _removeStamp[section.section_id] != visit) {
                    RemoveSectionResources(_sections[section.section_id].Desc, _scratchTexelHeaps, _scratchIndexHeaps, _scratchTitanHeaps);
                }
            }
        } else {
            _scratchTexelHeaps.clear();
            _scratchIndexHeaps.clear();
            _scratchTitanHeaps.clear();
        }
        for (const auto& section : updates) {
            AddSectionResources(section, _scratchTexelHeaps, _scratchIndexHeaps, _scratchTitanHeaps);
        }
        CompactResourceRefs(_scratchTexelHeaps);
        CompactResourceRefs(_scratchIndexHeaps);
        CompactResourceRefs(_scratchTitanHeaps);
        _scratchTitanHeapIds.clear();
        _scratchTitanHeapIds.reserve(_scratchTitanHeaps.size());
        for (const auto& entry : _scratchTitanHeaps) {
            _scratchTitanHeapIds.push_back(entry.Id);
        }
    }

    const auto& activeTexelHeaps = residencyMutated ? _scratchTexelHeaps : _residentTexelHeaps;
    const auto& activeIndexHeaps = residencyMutated ? _scratchIndexHeaps : _residentIndexHeaps;
    const auto& activeTitanHeapIds = residencyMutated ? _scratchTitanHeapIds : _titanClusterHeapIds;
    if (resources) {
        if (activeTitanHeapIds.size() > resources->MaxTitanClusterPages) return false;
        if (resources->CheckResident360 && resources->CheckLive) {
            for (const auto& entry : activeTexelHeaps) {
                if (!resources->CheckLive(resources->UserData, entry.Id, false)) return false;
            }
            for (const auto& entry : activeIndexHeaps) {
                if (!resources->CheckLive(resources->UserData, entry.Id, true)) return false;
            }
        }
    }

    // Pre-allocate ring storage before commit so journal recording is noexcept.
    if (sameEpoch && (!removed.empty() || !updates.empty()) && _dirtyJournal.size() < kDirtyJournalCapacity) {
        _dirtyJournal.resize(kDirtyJournalCapacity);
    }

    // All inputs are validated; commit atomically without risking partial state.
    if (residencyMutated) {
        _residentTexelHeaps.swap(_scratchTexelHeaps);
        _residentIndexHeaps.swap(_scratchIndexHeaps);
        _residentTitanHeaps.swap(_scratchTitanHeaps);
        _titanClusterHeapIds.swap(_scratchTitanHeapIds);
    }
    _epochChanged = !sameEpoch;
    _dirtySections.clear();
    if (!sameEpoch) {
        _epoch = epoch;
        ++_epochSerial;
        _dirtyGeneration = 0u;
        _journalHead = 0u;
        _journalCount = 0u;
        _journalEvictedMaxGen = 0u;
        _sections.clear();
    }
    if (_sections.size() <= maxId) {
        _sections.resize(maxId + 1u);
    }
    for (const auto id : removed) {
        auto& resident = _sections[id];
        if (sameEpoch && resident.Desc.layer_count) {
            _dirtySections.push_back(MakeDirtyBox(resident.Desc, kDirtySectionRemoved));
        }
        resident.Desc.layer_count = 0;
    }
    for (const auto& section : updates) {
        auto& resident = _sections[section.section_id];
        if (sameEpoch) {
            if (resident.Desc.layer_count) {
                _dirtySections.push_back(MakeDirtyBox(resident.Desc, kDirtySectionRemoved));
            }
            _dirtySections.push_back(MakeDirtyBox(section, kDirtySectionUpdated));
        }
        for (uint32_t i = 0; i < section.layer_count; ++i) {
            resident.Orders[i] = PhysicalOrder(section.layers[i]);
        }
        resident.Desc = section;
    }
    if (sameEpoch && _dirtySections.size() > 1u) {
        DeduplicateDirtyBoxes(_dirtySections);
    }
    if (sameEpoch && !_dirtySections.empty()) {
        ++_dirtyGeneration;
        RecordDirtyJournal(_dirtyGeneration, _dirtySections);
    }
    float eyeOffset[3]{};
    const bool validEye = ComputeBackfaceEyeOffset(view, eyeOffset);
    const double maskEps = validEye ? kBackfaceMaskTolerance : 0.0;
    _visible.clear();
    _visible.reserve(visible.size() * LUCIORA_LAYER_COUNT);
    for (const auto id : visible) {
        const auto& section = _sections[id].Desc;
        const uint32_t mask = MaskWithEyeOffset(section, view, eyeOffset, maskEps);
        for (uint32_t i = 0; i < section.layer_count; ++i) {
            const auto& layer = section.layers[i];
            const bool directional = layer.layer != LUCIORA_TRANSLUCENT && (validEye || !IsTitanClusterLayer(layer));
            _visible.push_back({&section, &layer, directional ? mask : 127u, _sections[id].Orders[i]});
        }
    }
    return true;
}

void VisibleScene::RecordDirtyJournal(uint64_t generation, std::span<const DirtySectionBox> boxes) noexcept {
    if (boxes.empty()) return;
    if (boxes.size() > kDirtyJournalCapacity || _dirtyJournal.size() < kDirtyJournalCapacity) {
        _journalHead = 0u;
        _journalCount = 0u;
        _journalEvictedMaxGen = generation;
        return;
    }
    if (_journalCount + boxes.size() > kDirtyJournalCapacity) {
        const size_t needEvict = (_journalCount + boxes.size()) - kDirtyJournalCapacity;
        for (size_t i = 0u; i < needEvict; ++i) {
            const auto& evicted = _dirtyJournal[(_journalHead + i) % kDirtyJournalCapacity];
            _journalEvictedMaxGen = std::max(_journalEvictedMaxGen, evicted.Generation);
        }
        _journalHead = (_journalHead + needEvict) % kDirtyJournalCapacity;
        _journalCount -= needEvict;
        // Strip any remaining partial entries of the highest evicted generation so the ring
        // always starts on a complete generation boundary (_journalEvictedMaxGen + 1).
        while (_journalCount > 0u && _dirtyJournal[_journalHead].Generation <= _journalEvictedMaxGen) {
            _journalHead = (_journalHead + 1u) % kDirtyJournalCapacity;
            --_journalCount;
        }
    }
    for (const auto& box : boxes) {
        const size_t tail = (_journalHead + _journalCount) % kDirtyJournalCapacity;
        _dirtyJournal[tail] = {generation, box};
        ++_journalCount;
    }
}

std::span<const VisibleLayer> VisibleScene::Layers() const noexcept { return _visible; }

bool VisibleScene::EpochChanged() const noexcept { return _epochChanged; }

uint64_t VisibleScene::Epoch() const noexcept { return _epoch; }

uint64_t VisibleScene::EpochSerial() const noexcept { return _epochSerial; }

uint64_t VisibleScene::DirtyGeneration() const noexcept { return _dirtyGeneration; }

DirtyJournalCursor VisibleScene::CurrentDirtyCursor() const noexcept {
    return {_sceneId, _epoch, _epochSerial, _dirtyGeneration};
}

std::span<const DirtySectionBox> VisibleScene::DirtySections() const noexcept { return _dirtySections; }

uint64_t VisibleScene::OldestJournalGeneration() const noexcept {
    return _journalCount > 0u ? _dirtyJournal[_journalHead].Generation : 0u;
}

uint64_t VisibleScene::MinResumableDirtyGeneration() const noexcept { return _journalEvictedMaxGen; }

size_t VisibleScene::DirtyJournalSize() const noexcept { return _journalCount; }

bool VisibleScene::DirtyJournalOverflowed() const noexcept { return _journalEvictedMaxGen > 0u; }

JournalStatus VisibleScene::QueryDirtyJournal(
    const DirtyJournalCursor& cursor,
    std::pmr::vector<DirtySectionBox>& outBoxes) const {
    outBoxes.clear();
    if (_epoch == 0u || _epochSerial == 0u ||
        cursor.SceneId != _sceneId || cursor.Epoch == 0u || cursor.Epoch != _epoch ||
        cursor.EpochSerial != _epochSerial || cursor.DirtyGeneration > _dirtyGeneration) {
        return JournalStatus::OverflowMustRebuild;
    }
    if (cursor.DirtyGeneration == _dirtyGeneration) {
        return JournalStatus::UpToDate;
    }
    if (cursor.DirtyGeneration < _journalEvictedMaxGen || _journalCount == 0u ||
        _dirtyJournal.size() < kDirtyJournalCapacity) {
        return JournalStatus::OverflowMustRebuild;
    }
    size_t lo = 0u;
    size_t hi = _journalCount;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2u;
        const auto& entry = _dirtyJournal[(_journalHead + mid) % kDirtyJournalCapacity];
        if (entry.Generation <= cursor.DirtyGeneration) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    if (lo >= _journalCount) {
        return JournalStatus::OverflowMustRebuild;
    }
    outBoxes.reserve(_journalCount - lo);
    for (size_t i = lo; i < _journalCount; ++i) {
        outBoxes.push_back(_dirtyJournal[(_journalHead + i) % kDirtyJournalCapacity].Box);
    }
    if (cursor.DirtyGeneration + 1u < _dirtyGeneration && outBoxes.size() > 1u) {
        DeduplicateDirtyBoxes(outBoxes);
    }
    return JournalStatus::HasDelta;
}

void VisibleScene::CollectResident(const luciora_world_view_desc& view, luciora_terrain_layer layer,
                                   std::pmr::vector<VisibleLayer>& output) const {
    output.clear();
    float eyeOffset[3]{};
    const bool validEye = ComputeBackfaceEyeOffset(view, eyeOffset);
    const double maskEps = validEye ? kBackfaceMaskTolerance : 0.0;
    const auto frustum = Frustum::From(view);
    for (size_t id = 1; id < _sections.size(); ++id) {
        const auto& resident = _sections[id];
        if (!resident.Desc.layer_count || !frustum.Intersects(resident.Desc, view)) continue;
        const uint32_t mask = MaskWithEyeOffset(resident.Desc, view, eyeOffset, maskEps);
        for (uint32_t i = 0; i < resident.Desc.layer_count; ++i) {
            const auto& desc = resident.Desc.layers[i];
            if (desc.layer != layer) continue;
            const bool directional = desc.layer != LUCIORA_TRANSLUCENT && (validEye || !IsTitanClusterLayer(desc));
            output.push_back({&resident.Desc, &desc, directional ? mask : 127u, resident.Orders[i]});
            break;
        }
    }
}

void VisibleScene::CollectResidentOrtho(const luciora_world_view_desc& orthoView, uint32_t bucketMask,
                                        luciora_terrain_layer layer, std::pmr::vector<VisibleLayer>& output) const {
    output.clear();
    const auto frustum = Frustum::From(orthoView);
    const uint32_t clampedMask = bucketMask & 0x7Fu;
    for (size_t id = 1; id < _sections.size(); ++id) {
        const auto& resident = _sections[id];
        if (!resident.Desc.layer_count || !frustum.Intersects(resident.Desc, orthoView)) continue;
        for (uint32_t i = 0; i < resident.Desc.layer_count; ++i) {
            const auto& desc = resident.Desc.layers[i];
            if (desc.layer != layer) continue;
            const uint32_t effectiveMask = (desc.layer != LUCIORA_TRANSLUCENT) ? clampedMask : 0x7Fu;
            output.push_back({&resident.Desc, &desc, effectiveMask, resident.Orders[i]});
            break;
        }
    }
}

void VisibleScene::CollectResidentAabb(const int32_t (&minBlock)[3], const int32_t (&maxBlock)[3],
                                       uint32_t bucketMask, luciora_terrain_layer layer,
                                       std::pmr::vector<VisibleLayer>& output) const {
    output.clear();
    if (minBlock[0] > maxBlock[0] || minBlock[1] > maxBlock[1] || minBlock[2] > maxBlock[2]) return;
    const uint32_t clampedMask = bucketMask & 0x7Fu;
    for (size_t id = 1; id < _sections.size(); ++id) {
        const auto& resident = _sections[id];
        if (!resident.Desc.layer_count) continue;
        bool intersects = true;
        for (unsigned axis = 0u; axis < 3u; ++axis) {
            const double secMin = double(resident.Desc.origin[axis]) + double(resident.Desc.min_xyz[axis]);
            const double secMax = double(resident.Desc.origin[axis]) + double(resident.Desc.max_xyz[axis]);
            if (secMax < double(minBlock[axis]) || secMin > double(maxBlock[axis])) {
                intersects = false;
                break;
            }
        }
        if (!intersects) continue;
        for (uint32_t i = 0; i < resident.Desc.layer_count; ++i) {
            const auto& desc = resident.Desc.layers[i];
            if (desc.layer != layer) continue;
            const uint32_t effectiveMask = (desc.layer != LUCIORA_TRANSLUCENT) ? clampedMask : 0x7Fu;
            output.push_back({&resident.Desc, &desc, effectiveMask, resident.Orders[i]});
            break;
        }
    }
}

void VisibleScene::CollectResidentRects2D(std::span<const BlockRect2D> rects,
                                          int32_t minY,
                                          int32_t maxY,
                                          uint32_t bucketMask,
                                          std::pmr::vector<VisibleLayer>& outSolid,
                                          std::pmr::vector<VisibleLayer>& outCutout,
                                          std::pmr::memory_resource* scratch) const {
    outSolid.clear();
    outCutout.clear();
    if (rects.empty() || minY > maxY || _sections.size() <= 1u) return;

    auto* tempMem = scratch ? scratch : outSolid.get_allocator().resource();
    std::pmr::vector<BlockRect2D> validRects(tempMem);
    validRects.reserve(rects.size());
    for (const auto& r : rects) {
        if (r.MinX <= r.MaxX && r.MinZ <= r.MaxZ) {
            validRects.push_back(r);
        }
    }
    if (validRects.empty()) return;

    // Sort by (MinZ, MaxZ, MinX, MaxX) first to merge overlapping/touching horizontal strips
    // with identical Z spans (exact interval union without introducing integer gaps).
    if (validRects.size() > 1u) {
        std::sort(validRects.begin(), validRects.end(), [](const BlockRect2D& a, const BlockRect2D& b) noexcept {
            if (a.MinZ != b.MinZ) return a.MinZ < b.MinZ;
            if (a.MaxZ != b.MaxZ) return a.MaxZ < b.MaxZ;
            if (a.MinX != b.MinX) return a.MinX < b.MinX;
            return a.MaxX < b.MaxX;
        });
        size_t write = 0u;
        for (size_t read = 1u; read < validRects.size(); ++read) {
            const auto& cur = validRects[read];
            auto& dst = validRects[write];
            if (cur.MinZ == dst.MinZ && cur.MaxZ == dst.MaxZ && cur.MinX <= dst.MaxX) {
                dst.MaxX = std::max(dst.MaxX, cur.MaxX);
            } else {
                validRects[++write] = cur;
            }
        }
        validRects.resize(write + 1u);

        // Sort by (MinX, MaxX, MinZ, MaxZ) to merge overlapping/touching vertical strips with
        // identical X spans and enable early break on r.MinX > secMaxX during scanning.
        std::sort(validRects.begin(), validRects.end(), [](const BlockRect2D& a, const BlockRect2D& b) noexcept {
            if (a.MinX != b.MinX) return a.MinX < b.MinX;
            if (a.MaxX != b.MaxX) return a.MaxX < b.MaxX;
            if (a.MinZ != b.MinZ) return a.MinZ < b.MinZ;
            return a.MaxZ < b.MaxZ;
        });
        write = 0u;
        for (size_t read = 1u; read < validRects.size(); ++read) {
            const auto& cur = validRects[read];
            auto& dst = validRects[write];
            if (cur.MinX == dst.MinX && cur.MaxX == dst.MaxX && cur.MinZ <= dst.MaxZ) {
                dst.MaxZ = std::max(dst.MaxZ, cur.MaxZ);
            } else {
                validRects[++write] = cur;
            }
        }
        validRects.resize(write + 1u);
    }

    int32_t unionMinX = validRects[0].MinX;
    int32_t unionMaxX = validRects[0].MaxX;
    int32_t unionMinZ = validRects[0].MinZ;
    int32_t unionMaxZ = validRects[0].MaxZ;
    for (size_t i = 1u; i < validRects.size(); ++i) {
        unionMinX = std::min(unionMinX, validRects[i].MinX);
        unionMaxX = std::max(unionMaxX, validRects[i].MaxX);
        unionMinZ = std::min(unionMinZ, validRects[i].MinZ);
        unionMaxZ = std::max(unionMaxZ, validRects[i].MaxZ);
    }

    const double uMinX = double(unionMinX);
    const double uMaxX = double(unionMaxX);
    const double uMinY = double(minY);
    const double uMaxY = double(maxY);
    const double uMinZ = double(unionMinZ);
    const double uMaxZ = double(unionMaxZ);
    const bool singleRect = validRects.size() == 1u;
    const uint32_t clampedMask = bucketMask & 0x7Fu;

    for (size_t id = 1u; id < _sections.size(); ++id) {
        const auto& resident = _sections[id];
        if (!resident.Desc.layer_count) continue;

        const double secMinX = double(resident.Desc.origin[0]) + double(resident.Desc.min_xyz[0]);
        const double secMaxX = double(resident.Desc.origin[0]) + double(resident.Desc.max_xyz[0]);
        if (secMaxX < uMinX || secMinX > uMaxX) continue;

        const double secMinZ = double(resident.Desc.origin[2]) + double(resident.Desc.min_xyz[2]);
        const double secMaxZ = double(resident.Desc.origin[2]) + double(resident.Desc.max_xyz[2]);
        if (secMaxZ < uMinZ || secMinZ > uMaxZ) continue;

        const double secMinY = double(resident.Desc.origin[1]) + double(resident.Desc.min_xyz[1]);
        const double secMaxY = double(resident.Desc.origin[1]) + double(resident.Desc.max_xyz[1]);
        if (secMaxY < uMinY || secMinY > uMaxY) continue;

        bool hit = singleRect;
        if (!hit) {
            for (const auto& r : validRects) {
                if (double(r.MinX) > secMaxX) break;
                if (secMinX <= double(r.MaxX) && secMaxZ >= double(r.MinZ) && secMinZ <= double(r.MaxZ)) {
                    hit = true;
                    break;
                }
            }
        }
        if (!hit) continue;

        for (uint32_t i = 0u; i < resident.Desc.layer_count; ++i) {
            const auto& desc = resident.Desc.layers[i];
            if (desc.layer == LUCIORA_SOLID) {
                outSolid.push_back({&resident.Desc, &desc, clampedMask, resident.Orders[i]});
            } else if (desc.layer == LUCIORA_CUTOUT) {
                outCutout.push_back({&resident.Desc, &desc, clampedMask, resident.Orders[i]});
            }
        }
    }
}

std::span<const luciora_resource_id> VisibleScene::TitanResidentClusterHeaps() const noexcept {
    return _titanClusterHeapIds;
}

size_t VisibleScene::Emit(const VisibleLayer& item, uint32_t firstInstance, std::span<TerrainArgument, LUCIORA_BUCKET_COUNT> output) noexcept {
    const auto& layer = *item.Layer;
    size_t count = 0;
    if (layer.index_resource_id) {
        if (!layer.index_count) return 0;
        const auto stride = layer.index_byte_size / layer.index_count;
        if ((stride != 2 && stride != 4) || layer.index_byte_offset % stride || layer.index_byte_offset / stride > kMaxOffset) return 0;
        output[0] = {layer.index_count, 1, uint32_t(layer.index_byte_offset / stride), 0, firstInstance};
        return 1;
    }
    if (item.Mask == 127) {
        output[0] = {layer.face_count * 6, 1, 0, 0, firstInstance};
        return 1;
    }
    uint32_t end = 0;
    for (auto order = item.Order; order; order >>= 3) {
        const uint32_t j = (order & 7u) - 1;
        if (!(item.Mask & (1u << j))) continue;
        const auto range = layer.buckets[j];
        if (count && end == range.start_quad) {
            output[count - 1].Count += range.quad_count * 6;
        } else {
            output[count] = {range.quad_count * 6, 1, range.start_quad * 6,
                             0, firstInstance + uint32_t(count)};
            ++count;
        }
        end = range.start_quad + range.quad_count;
    }
    return count;
}

float VisibleScene::Visibility(int64_t start, int64_t now, int64_t duration) noexcept {
    if (duration <= 0) return 1.f;
    if (now <= start) return 0.f;
    const uint64_t age = uint64_t(now) - uint64_t(start);
    return age >= uint64_t(duration) ? 1.f : float(age) / float(duration);
}

bool VisibleScene::Subdraw(const VisibleLayer& item, int32_t baseVertex, TerrainHeader& header) noexcept {
    const auto& layer = *item.Layer;
    header = {};
    std::copy_n(item.Section->origin, 3, header.Origin);
    header.Visibility = 1.0f;
    header.Face = layer.face_texel_offset;
    header.Baked = layer.baked_texel_offset;
    return baseVertex == 0;
}
}  // namespace luciora
