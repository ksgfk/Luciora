#include "world/titan_heightmap.h"

#include "core/visible_scene.h"
#include "graph/frame_upload.h"
#include "pipeline/luisa_pass.h"
#include "world/titan_vsm.h"
#include "world/world_renderer.h"

#include <radray/logger.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <numeric>
#include <vector>

namespace luciora {
namespace {

constexpr double kDirtyCellMargin = 0.1;
constexpr int64_t kReanchorDistanceXZ = 16384;
constexpr int64_t kReanchorDistanceY = 1024;
constexpr double kCollectHalfSpanY = 65536.0;
constexpr uint32_t kMaxComputeGroupsPerDim = 65535u;
constexpr uint32_t kSplatComputeBlockSize = 64u;

constexpr int32_t FloorDiv(int32_t value, int32_t divisor) noexcept {
    const int32_t q = value / divisor;
    const int32_t r = value % divisor;
    return (r < 0) ? (q - 1) : q;
}

constexpr int32_t ClampBlockCoord(double value) noexcept {
    return static_cast<int32_t>(std::clamp(
        value,
        static_cast<double>(std::numeric_limits<int32_t>::min() + 1),
        static_cast<double>(std::numeric_limits<int32_t>::max() - 1)));
}

void MarkDirtyBit(std::span<uint32_t> bits, uint32_t level, uint32_t tx, uint32_t ty) noexcept {
    const uint32_t bitIdx = level * shaders::kTitanHmapCellsPerLevel +
                            ty * shaders::kTitanHmapGridDim + tx;
    bits[bitIdx >> 5u] |= (1u << (bitIdx & 31u));
}

void MarkDirtyRow(std::span<uint32_t> bits, uint32_t level, uint32_t ty) noexcept {
    const uint32_t wordBase = (level * shaders::kTitanHmapCellsPerLevel +
                               ty * shaders::kTitanHmapGridDim) >>
                              5u;
    constexpr uint32_t kWordsPerRow = shaders::kTitanHmapGridDim / 32u;
    for (uint32_t w = 0u; w < kWordsPerRow; ++w) {
        bits[wordBase + w] = 0xFFFFFFFFu;
    }
}

void MarkDirtyColumn(std::span<uint32_t> bits, uint32_t level, uint32_t tx) noexcept {
    const uint32_t wordOffset = tx >> 5u;
    const uint32_t mask = 1u << (tx & 31u);
    const uint32_t levelWordBase = (level * shaders::kTitanHmapCellsPerLevel) >> 5u;
    constexpr uint32_t kWordsPerRow = shaders::kTitanHmapGridDim / 32u;
    for (uint32_t ty = 0u; ty < shaders::kTitanHmapGridDim; ++ty) {
        bits[levelWordBase + ty * kWordsPerRow + wordOffset] |= mask;
    }
}

void MarkDirtyCellRect(std::span<uint32_t> bits,
                       uint32_t level,
                       int32_t originX,
                       int32_t originZ,
                       int32_t minCellX,
                       int32_t minCellZ,
                       int32_t maxCellX,
                       int32_t maxCellZ) noexcept {
    constexpr int32_t kMaxSpan = static_cast<int32_t>(shaders::kTitanHmapGridDim - 1u);
    const int32_t cx0 = std::max(minCellX, originX);
    const int32_t cx1 = std::min(maxCellX, originX + kMaxSpan);
    const int32_t cz0 = std::max(minCellZ, originZ);
    const int32_t cz1 = std::min(maxCellZ, originZ + kMaxSpan);
    if (cx0 > cx1 || cz0 > cz1) return;
    constexpr uint32_t kMask = shaders::kTitanHmapGridDim - 1u;
    for (int32_t cz = cz0; cz <= cz1; ++cz) {
        const uint32_t ty = static_cast<uint32_t>(cz) & kMask;
        for (int32_t cx = cx0; cx <= cx1; ++cx) {
            const uint32_t tx = static_cast<uint32_t>(cx) & kMask;
            MarkDirtyBit(bits, level, tx, ty);
        }
    }
}

void MarkToroidalScrollStrips(std::span<uint32_t> bits,
                              uint32_t level,
                              int32_t cellBlocks,
                              int32_t prevOrigX,
                              int32_t prevOrigZ,
                              int32_t newOrigX,
                              int32_t newOrigZ,
                              std::pmr::vector<BlockRect2D>& outRects) {
    constexpr int32_t kDim = static_cast<int32_t>(shaders::kTitanHmapGridDim);
    constexpr uint32_t kMask = shaders::kTitanHmapGridDim - 1u;
    const int64_t dx = int64_t(newOrigX) - int64_t(prevOrigX);
    const int64_t dz = int64_t(newOrigZ) - int64_t(prevOrigZ);
    const int64_t newMaxBlockX = int64_t(newOrigX + kDim) * cellBlocks;
    const int64_t newMinBlockX = int64_t(newOrigX) * cellBlocks;
    const int64_t newMaxBlockZ = int64_t(newOrigZ + kDim) * cellBlocks;
    const int64_t newMinBlockZ = int64_t(newOrigZ) * cellBlocks;
    const auto pushPaddedRect = [&](int64_t minX, int64_t minZ, int64_t maxX, int64_t maxZ) {
        outRects.push_back({ClampBlockCoord(static_cast<double>(minX) - 1.0),
                            ClampBlockCoord(static_cast<double>(minZ) - 1.0),
                            ClampBlockCoord(static_cast<double>(maxX) + 1.0),
                            ClampBlockCoord(static_cast<double>(maxZ) + 1.0)});
    };

    if (dx > 0) {
        const int32_t xStart = prevOrigX + kDim;
        const int32_t xEnd = newOrigX + kDim;
        for (int32_t wx = xStart; wx < xEnd; ++wx) {
            MarkDirtyColumn(bits, level, static_cast<uint32_t>(wx) & kMask);
        }
        pushPaddedRect(int64_t(xStart) * cellBlocks, newMinBlockZ, int64_t(xEnd) * cellBlocks, newMaxBlockZ);
    } else if (dx < 0) {
        for (int32_t wx = newOrigX; wx < prevOrigX; ++wx) {
            MarkDirtyColumn(bits, level, static_cast<uint32_t>(wx) & kMask);
        }
        pushPaddedRect(int64_t(newOrigX) * cellBlocks, newMinBlockZ, int64_t(prevOrigX) * cellBlocks, newMaxBlockZ);
    }

    if (dz > 0) {
        const int32_t zStart = prevOrigZ + kDim;
        const int32_t zEnd = newOrigZ + kDim;
        for (int32_t wz = zStart; wz < zEnd; ++wz) {
            MarkDirtyRow(bits, level, static_cast<uint32_t>(wz) & kMask);
        }
        pushPaddedRect(newMinBlockX, int64_t(zStart) * cellBlocks, newMaxBlockX, int64_t(zEnd) * cellBlocks);
    } else if (dz < 0) {
        for (int32_t wz = newOrigZ; wz < prevOrigZ; ++wz) {
            MarkDirtyRow(bits, level, static_cast<uint32_t>(wz) & kMask);
        }
        pushPaddedRect(newMinBlockX, int64_t(newOrigZ) * cellBlocks, newMaxBlockX, int64_t(prevOrigZ) * cellBlocks);
    }
}

}  // namespace

void TitanHeightmap::Reset() noexcept {
    _accumBuffer = {};
    _clipmapTexture = {};
    _splatClusterBuffer = {};
    _splatClusterCapacity = 0u;
    _allowReadback = false;
    _hasState = false;
    _cachedDirtyCursor = {};
    _cachedDimensionFlags = 0u;
    std::fill(std::begin(_anchorBlock), std::end(_anchorBlock), 0);
    std::fill(std::begin(_originCell), std::end(_originCell), 0);
    _lastUpdatedCells = 0u;
    _updatedThisFrame = false;
    _wasFullRebuildThisFrame = false;
    _lastReplayedDirtyBoxCount = 0u;
    _pending = {};
    _clearProgram = {};
    _splatProgram = {};
    _resolveProgram = {};
}

void TitanHeightmap::Invalidate() noexcept {
    _hasState = false;
    _cachedDirtyCursor = {};
    _cachedDimensionFlags = 0u;
    _lastUpdatedCells = 0u;
    _updatedThisFrame = false;
    _wasFullRebuildThisFrame = false;
    _lastReplayedDirtyBoxCount = 0u;
    _pending = {};
}

void TitanHeightmap::CommitState() noexcept {
    if (!_pending.Valid) return;
    if (_pending.InvalidateOnCommit) {
        Invalidate();
        return;
    }
    _hasState = true;
    _cachedDirtyCursor = _pending.Cursor;
    _cachedDimensionFlags = _pending.DimensionFlags;
    std::copy_n(_pending.AnchorBlock, 3u, _anchorBlock);
    std::copy_n(_pending.OriginCell, 4u, _originCell);
    _lastUpdatedCells = _pending.UpdatedCells;
    _updatedThisFrame = _pending.Updated;
    _wasFullRebuildThisFrame = _pending.FullRebuild;
    _lastReplayedDirtyBoxCount = _pending.ReplayedDirtyBoxCount;
    _pending = {};
}

void TitanHeightmap::RollbackState() noexcept {
    _pending = {};
}

uint32_t TitanHeightmap::MaxClustersPerSplatDispatch(const DeviceCaps& caps) noexcept {
    constexpr uint64_t kElementBytes = sizeof(shaders::TitanClusterInstanceData);
    const uint64_t safeBlock = kSplatComputeBlockSize;
    uint64_t maxElems = uint64_t{kMaxComputeGroupsPerDim} * safeBlock;
    if (caps.MaxStorageBufferRange > 0u) {
        const uint64_t storageAlign = std::max<uint64_t>(4u, caps.StorageBufferOffsetAlignment);
        const uint64_t baseAlign = std::lcm(storageAlign, kElementBytes);
        const uint64_t headroom = baseAlign + 4u;
        if (caps.MaxStorageBufferRange > headroom + kElementBytes) {
            const uint64_t maxByStorage = (caps.MaxStorageBufferRange - headroom) / kElementBytes;
            maxElems = std::min(maxElems, maxByStorage);
        } else {
            maxElems = 1u;
        }
    }
    if (maxElems > safeBlock) {
        maxElems = (maxElems / safeBlock) * safeBlock;
    }
    return static_cast<uint32_t>(std::clamp<uint64_t>(maxElems, 1u, UINT32_MAX));
}

bool TitanHeightmap::HasCommittedState() const noexcept {
    return _hasState;
}

uint32_t TitanHeightmap::LastUpdatedCells() const noexcept {
    return _lastUpdatedCells;
}

bool TitanHeightmap::WasUpdatedThisFrame() const noexcept {
    return _updatedThisFrame;
}

bool TitanHeightmap::WasFullRebuildThisFrame() const noexcept {
    return _wasFullRebuildThisFrame;
}

uint32_t TitanHeightmap::LastReplayedDirtyBoxCount() const noexcept {
    return _lastReplayedDirtyBoxCount;
}

DirtyJournalCursor TitanHeightmap::LastCommittedCursor() const noexcept {
    return _hasState ? _cachedDirtyCursor : DirtyJournalCursor{};
}

uint64_t TitanHeightmap::SplatClusterCapacity() const noexcept {
    return _splatClusterCapacity;
}

bool TitanHeightmap::EnsurePrograms(LuisaShaderRuntime& luisa) {
    if (!_clearProgram) _clearProgram = luisa.Acquire(shaders::TitanHmapClearShaderDesc());
    if (!_splatProgram) _splatProgram = luisa.Acquire(shaders::TitanHmapSplatShaderDesc());
    if (!_resolveProgram) _resolveProgram = luisa.Acquire(shaders::TitanHmapResolveShaderDesc());
    return bool(_clearProgram) && bool(_splatProgram) && bool(_resolveProgram);
}

bool TitanHeightmap::EnsurePersistentResources(radray::gpu::Device& device, bool allowReadback) {
    const bool needReadbackUpgrade = allowReadback && !_allowReadback;
    if (_accumBuffer && _clipmapTexture && !needReadbackUpgrade) {
        return true;
    }

    using radray::gpu::BufferUse;
    using radray::gpu::TextureDimension;
    using radray::gpu::TextureFormat;
    using radray::gpu::TextureUse;
    const bool rb = allowReadback || _allowReadback;
    const auto texUsage = rb
                              ? (TextureUse::Resource | TextureUse::UnorderedAccess | TextureUse::CopySource)
                              : (TextureUse::Resource | TextureUse::UnorderedAccess);
    const auto bufUsage = rb
                              ? (BufferUse::Resource | BufferUse::UnorderedAccess | BufferUse::CopySource)
                              : (BufferUse::Resource | BufferUse::UnorderedAccess);

    // 2 levels x 512 x 512 cells x 2 independent uint32_t height channels (solid, canopy) = 4.0 MiB.
    const uint64_t accumBytes = uint64_t{shaders::kTitanHmapTotalCells} * 2u * sizeof(uint32_t);
    auto accumBuf = radray::GpuBuffer::Create(device, {.Size = accumBytes,
                                                       .Usage = bufUsage,
                                                       .Memory = radray::GpuBufferMemory::DeviceLocal});
    auto clipmapTex = radray::GpuTexture::Create(device, {.Dim = TextureDimension::Dim2D,
                                                          .Width = shaders::kTitanHmapAtlasWidth,
                                                          .Height = shaders::kTitanHmapAtlasHeight,
                                                          .ArrayLayers = 1u,
                                                          .MipLevels = 1u,
                                                          .Format = TextureFormat::RG16_FLOAT,
                                                          .Usage = texUsage});
    if (!accumBuf || !clipmapTex) {
        RADRAY_ERR_LOG("Failed creating persistent Titan heightmap clipmap resources");
        return false;
    }
    _accumBuffer = accumBuf.Release();
    _clipmapTexture = clipmapTex.Release();
    _allowReadback = rb;
    _hasState = false;
    _cachedDirtyCursor = {};
    _cachedDimensionFlags = 0u;
    _pending = {};
    return true;
}

bool TitanHeightmap::Build(
    WorldGraph& graph,
    const CompiledWorldFrame& frame,
    const TitanHeightmapSettings& settings,
    TitanHeightmapOutputs& out,
    const TitanHeightmapClusterInput* prepackedClusters) {
    out = {};
    _pending = {};
    struct FailGuard {
        TitanHeightmap* Self{};
        bool Ok{false};
        ~FailGuard() noexcept {
            if (!Ok && Self) Self->RollbackState();
        }
    } failGuard{this, false};

    if (!frame.Scene || !frame.Scene->RawScene()) {
        _pending.Valid = true;
        _pending.InvalidateOnCommit = true;
        failGuard.Ok = true;
        return true;
    }

    if (!EnsurePrograms(graph.Luisa) ||
        !EnsurePersistentResources(graph.Luisa.Device(), settings.AllowReadback)) {
        return false;
    }

    const auto& view = frame.Scene->View();
    const auto* rawScene = frame.Scene->RawScene();
    const int32_t camX = view.camera_block[0];
    const int32_t camY = view.camera_block[1];
    const int32_t camZ = view.camera_block[2];

    constexpr int32_t kHalfDim = static_cast<int32_t>(shaders::kTitanHmapGridDim / 2u);
    const int32_t origin0X = FloorDiv(camX, 4) * 4 - kHalfDim;
    const int32_t origin0Z = FloorDiv(camZ, 4) * 4 - kHalfDim;
    const int32_t camCell1X = FloorDiv(camX, 2);
    const int32_t camCell1Z = FloorDiv(camZ, 2);
    const int32_t origin1X = FloorDiv(camCell1X, 4) * 4 - kHalfDim;
    const int32_t origin1Z = FloorDiv(camCell1Z, 4) * 4 - kHalfDim;
    const int32_t newOrigin[4]{origin0X, origin0Z, origin1X, origin1Z};

    int32_t anchorBlock[3]{_anchorBlock[0], _anchorBlock[1], _anchorBlock[2]};
    bool reanchored = false;
    if (!_hasState) {
        // Keep X and Z anchors even so Level 1 integer cell conversion (Anchor / 2) is exact.
        anchorBlock[0] = FloorDiv(camX, 2) * 2;
        anchorBlock[1] = camY;
        anchorBlock[2] = FloorDiv(camZ, 2) * 2;
        reanchored = true;
    } else if (std::abs(int64_t(camX) - int64_t(anchorBlock[0])) > kReanchorDistanceXZ ||
               std::abs(int64_t(camY) - int64_t(anchorBlock[1])) > kReanchorDistanceY ||
               std::abs(int64_t(camZ) - int64_t(anchorBlock[2])) > kReanchorDistanceXZ) {
        anchorBlock[0] = FloorDiv(camX, 2) * 2;
        anchorBlock[1] = camY;
        anchorBlock[2] = FloorDiv(camZ, 2) * 2;
        reanchored = true;
    }

    auto& scratch = graph.Imports.Slot().GetScratchMemoryResource();
    auto& memory = graph.Imports.Slot().GetMemoryResource();
    const auto sceneCursor = rawScene->CurrentDirtyCursor();
    const uint32_t dimFlags = frame.Scene->HasEnvironment() ? frame.Scene->Environment().dimension_flags : 0u;
    std::pmr::vector<DirtySectionBox> journalBoxes(&scratch);
    const JournalStatus journalStatus =
        _hasState ? rawScene->QueryDirtyJournal(_cachedDirtyCursor, journalBoxes)
                  : JournalStatus::OverflowMustRebuild;
    const bool journalOverflow = (journalStatus == JournalStatus::OverflowMustRebuild);
    const bool dimChanged = !_hasState || dimFlags != _cachedDimensionFlags;

    const int64_t dx0 = int64_t(origin0X) - int64_t(_originCell[0]);
    const int64_t dz0 = int64_t(origin0Z) - int64_t(_originCell[1]);
    const int64_t dx1 = int64_t(origin1X) - int64_t(_originCell[2]);
    const int64_t dz1 = int64_t(origin1Z) - int64_t(_originCell[3]);
    constexpr int64_t kDim64 = shaders::kTitanHmapGridDim;
    const bool scrollOverflow = !_hasState ||
                                std::abs(dx0) >= kDim64 || std::abs(dz0) >= kDim64 ||
                                std::abs(dx1) >= kDim64 || std::abs(dz1) >= kDim64;
    const bool fullRebuild = reanchored || journalOverflow || dimChanged || scrollOverflow;

    const bool scrolled = (dx0 != 0) || (dz0 != 0) || (dx1 != 0) || (dz1 != 0);
    const bool hasIncrementalDirty =
        !fullRebuild && journalStatus == JournalStatus::HasDelta && !journalBoxes.empty();
    const uint32_t replayedDirtyBoxes = hasIncrementalDirty ? static_cast<uint32_t>(journalBoxes.size()) : 0u;
    const bool mayHaveDirtyCells = fullRebuild || scrolled || hasIncrementalDirty;

    std::span<uint32_t> dirtyBits{};
    std::pmr::vector<BlockRect2D> dirtyRects(&scratch);
    bool hasDirtyCells = false;
    uint32_t updatedCells = 0u;

    if (mayHaveDirtyCells) {
        dirtyBits = FrameArray<uint32_t>(memory, shaders::kTitanHmapDirtyBitsetWords);
        std::fill(dirtyBits.begin(), dirtyBits.end(), 0u);
        hasDirtyCells = fullRebuild;
        updatedCells = fullRebuild ? shaders::kTitanHmapTotalCells : 0u;

        if (!fullRebuild) {
            MarkToroidalScrollStrips(dirtyBits, 0u, 1, _originCell[0], _originCell[1], origin0X, origin0Z, dirtyRects);
            MarkToroidalScrollStrips(dirtyBits, 1u, 2, _originCell[2], _originCell[3], origin1X, origin1Z, dirtyRects);
            if (hasIncrementalDirty) {
                for (const auto& sec : journalBoxes) {
                    const double wMinX = double(sec.Origin[0]) + double(sec.MinLocal[0]) - kDirtyCellMargin;
                    const double wMaxX = double(sec.Origin[0]) + double(sec.MaxLocal[0]) + kDirtyCellMargin;
                    const double wMinZ = double(sec.Origin[2]) + double(sec.MinLocal[2]) - kDirtyCellMargin;
                    const double wMaxZ = double(sec.Origin[2]) + double(sec.MaxLocal[2]) + kDirtyCellMargin;

                    const int32_t l0MinX = ClampBlockCoord(std::floor(wMinX));
                    const int32_t l0MinZ = ClampBlockCoord(std::floor(wMinZ));
                    const int32_t l0MaxX = ClampBlockCoord(std::floor(wMaxX));
                    const int32_t l0MaxZ = ClampBlockCoord(std::floor(wMaxZ));
                    const int32_t l1MinX = ClampBlockCoord(std::floor(wMinX * 0.5));
                    const int32_t l1MinZ = ClampBlockCoord(std::floor(wMinZ * 0.5));
                    const int32_t l1MaxX = ClampBlockCoord(std::floor(wMaxX * 0.5));
                    const int32_t l1MaxZ = ClampBlockCoord(std::floor(wMaxZ * 0.5));

                    MarkDirtyCellRect(dirtyBits, 0u, origin0X, origin0Z, l0MinX, l0MinZ, l0MaxX, l0MaxZ);
                    MarkDirtyCellRect(dirtyBits, 1u, origin1X, origin1Z, l1MinX, l1MinZ, l1MaxX, l1MaxZ);
                    dirtyRects.push_back({ClampBlockCoord(std::min(double(l0MinX), double(l1MinX) * 2.0) - 1.0),
                                          ClampBlockCoord(std::min(double(l0MinZ), double(l1MinZ) * 2.0) - 1.0),
                                          ClampBlockCoord(std::max(double(l0MaxX) + 1.0, (double(l1MaxX) + 1.0) * 2.0) + 1.0),
                                          ClampBlockCoord(std::max(double(l0MaxZ) + 1.0, (double(l1MaxZ) + 1.0) * 2.0) + 1.0)});
                }
            }
            updatedCells = 0u;
            for (const uint32_t word : dirtyBits) {
                updatedCells += static_cast<uint32_t>(std::popcount(word));
            }
            hasDirtyCells = updatedCells > 0u;
        } else {
            constexpr int32_t kDim = static_cast<int32_t>(shaders::kTitanHmapGridDim);
            dirtyRects.push_back({ClampBlockCoord(double(origin1X) * 2.0 - 1.0),
                                  ClampBlockCoord(double(origin1Z) * 2.0 - 1.0),
                                  ClampBlockCoord(double(origin1X + kDim) * 2.0 + 1.0),
                                  ClampBlockCoord(double(origin1Z + kDim) * 2.0 + 1.0)});
        }
    }

    const auto clipmapHandle = graph.Graph.ImportPersistentOwned(_clipmapTexture);

    if (hasDirtyCells) {
        radray::RDGBufferHandle clusterBuf{};
        uint32_t solidCount = 0u;
        uint32_t cutoutCount = 0u;

        if (prepackedClusters != nullptr) {
            clusterBuf = prepackedClusters->Buffer;
            solidCount = prepackedClusters->SolidCount;
            cutoutCount = prepackedClusters->CutoutCount;
        } else {
            const bool extendedColor = (frame.Scene->Context().TerrainFlags & 1u) != 0u;
            std::pmr::vector<VisibleLayer> solidLayers(&scratch);
            std::pmr::vector<VisibleLayer> cutoutLayers(&scratch);
            const int32_t collectMinY = ClampBlockCoord(double(anchorBlock[1]) - kCollectHalfSpanY);
            const int32_t collectMaxY = ClampBlockCoord(double(anchorBlock[1]) + kCollectHalfSpanY);
            rawScene->CollectResidentRects2D(
                dirtyRects, collectMinY, collectMaxY, 0x7Fu, solidLayers, cutoutLayers, &scratch);
            const auto notTitan = [](const VisibleLayer& l) noexcept {
                return !l.Layer || l.Layer->format != LUCIORA_TERRAIN_TITAN_CLUSTER_SOA;
            };
            std::erase_if(solidLayers, notTitan);
            std::erase_if(cutoutLayers, notTitan);

            std::pmr::vector<shaders::TitanClusterInstanceData> packedClusters(&scratch);
            if (!solidLayers.empty() &&
                !frame.Scene->PackResidentClusters(scratch, solidLayers, extendedColor, packedClusters)) {
                RADRAY_ERR_LOG("TitanHeightmap: failed packing resident SOLID clusters");
                return false;
            }
            solidCount = static_cast<uint32_t>(packedClusters.size());
            if (!cutoutLayers.empty() &&
                !frame.Scene->PackResidentClusters(scratch, cutoutLayers, extendedColor, packedClusters)) {
                RADRAY_ERR_LOG("TitanHeightmap: failed packing resident CUTOUT clusters");
                return false;
            }
            const uint64_t total64 = packedClusters.size();
            if (total64 > UINT32_MAX) {
                RADRAY_ERR_LOG("TitanHeightmap: resident cluster count overflow ({})", total64);
                return false;
            }
            cutoutCount = static_cast<uint32_t>(total64) - solidCount;
            if (total64 > 0u) {
                const uint64_t requiredBytes = total64 * sizeof(shaders::TitanClusterInstanceData);
                if (!EnsurePersistentDeviceBuffer(
                        graph.Imports.Slot(),
                        graph.Luisa.Device(),
                        _splatClusterBuffer,
                        _splatClusterCapacity,
                        requiredBytes,
                        radray::gpu::BufferUse::Resource,
                        "TitanHeightmap.SplatClusters")) {
                    return false;
                }
                clusterBuf = graph.Graph.ImportPersistentOwned(_splatClusterBuffer);
                UploadClusterBufferChunked(graph.Graph, scratch, clusterBuf, std::move(packedClusters));
                graph.Graph.MarkOutput(clusterBuf);
            }
        }

        const uint64_t totalCandidates64 = uint64_t{solidCount} + uint64_t{cutoutCount};
        if (totalCandidates64 > UINT32_MAX) {
            RADRAY_ERR_LOG("TitanHeightmap: cluster count overflow ({} + {})", solidCount, cutoutCount);
            return false;
        }
        const uint32_t totalCandidates = static_cast<uint32_t>(totalCandidates64);
        const bool bindlessReady = (totalCandidates == 0u) ||
                                   (clusterBuf.IsValid() &&
                                    frame.Scene->BindlessEnabled() &&
                                    frame.Scene->UploadBindless(graph.Graph) &&
                                    frame.Scene->TerrainPageCount() > 0u);
        if (totalCandidates > 0u && !bindlessReady) {
            RADRAY_ERR_LOG("TitanHeightmap: cannot splat {} resident clusters without bindless pages", totalCandidates);
            return false;
        }

        const auto accumHandle = graph.Graph.ImportPersistentOwned(_accumBuffer);
        const auto dirtyBitsetBuf = graph.Graph.CreateDynamicBuffer(
            {.MaxSize = dirtyBits.size_bytes(),
             .Usage = radray::gpu::BufferUse::Resource,
             .Alignment = sizeof(uint32_t),
             .Residency = ResolveDynamicBufferResidency()},
            radray::RDGUploadSource::BorrowedBytes(std::as_bytes(dirtyBits)));

        shaders::TitanHmapParams params{};
        std::copy_n(newOrigin, 4u, params.OriginCell);
        params.AnchorBlock[0] = anchorBlock[0];
        params.AnchorBlock[1] = anchorBlock[1];
        params.AnchorBlock[2] = anchorBlock[2];
        params.AnchorBlock[3] = 0;
        params.SolidCandidateCount = solidCount;
        params.CutoutCandidateCount = cutoutCount;
        params.FullRebuild = fullRebuild ? 1u : 0u;

        if (!AddLuisaComputePass(
                graph.Graph,
                "Titan.HmapClear",
                BindLuisaArgs(
                    _clearProgram,
                    params,
                    LuisaBufferInput{.Buffer = dirtyBitsetBuf},
                    LuisaBufferInput{.Buffer = accumHandle}),
                shaders::kTitanHmapAtlasWidth,
                shaders::kTitanHmapAtlasHeight,
                1u)) {
            RADRAY_ERR_LOG("Failed building Titan.HmapClear pass");
            return false;
        }

        if (totalCandidates > 0u) {
            const auto pagesInput = frame.Scene->TerrainBindlessInput();
            uint32_t maxPerDispatch = MaxClustersPerSplatDispatch(graph.Luisa.Caps());
            if (settings.MaxClustersPerSplatBatch > 0u) {
                maxPerDispatch = std::min(maxPerDispatch, settings.MaxClustersPerSplatBatch);
            }
            for (uint32_t subOff = 0u; subOff < totalCandidates; subOff += maxPerDispatch) {
                const uint32_t subCount = std::min(maxPerDispatch, totalCandidates - subOff);
                const uint64_t sliceOffset = uint64_t{subOff} * sizeof(shaders::TitanClusterInstanceData);
                const uint64_t sliceBytes = uint64_t{subCount} * sizeof(shaders::TitanClusterInstanceData);
                shaders::TitanHmapParams batchParams = params;
                batchParams.BatchClusterOffset = subOff;
                batchParams.BatchClusterCount = subCount;
                if (!AddLuisaComputePass(
                        graph.Graph,
                        "Titan.HmapSplat",
                        BindLuisaArgs(
                            _splatProgram,
                            batchParams,
                            pagesInput,
                            LuisaBufferInput{.Buffer = clusterBuf, .Offset = sliceOffset, .Size = sliceBytes},
                            LuisaBufferInput{.Buffer = dirtyBitsetBuf},
                            LuisaBufferInput{.Buffer = accumHandle}),
                        subCount,
                        1u,
                        1u)) {
                    RADRAY_ERR_LOG("Failed building Titan.HmapSplat pass");
                    return false;
                }
            }
        }

        if (!AddLuisaComputePass(
                graph.Graph,
                "Titan.HmapResolve",
                BindLuisaArgs(
                    _resolveProgram,
                    params,
                    LuisaBufferInput{.Buffer = dirtyBitsetBuf},
                    LuisaBufferInput{.Buffer = accumHandle},
                    LuisaTextureInput{.Texture = clipmapHandle}),
                shaders::kTitanHmapAtlasWidth,
                shaders::kTitanHmapAtlasHeight,
                1u)) {
            RADRAY_ERR_LOG("Failed building Titan.HmapResolve pass");
            return false;
        }

        graph.Graph.MarkOutput(accumHandle);
        graph.Graph.MarkOutput(clipmapHandle);
    }

    _pending.Valid = true;
    _pending.InvalidateOnCommit = false;
    _pending.Updated = hasDirtyCells;
    _pending.FullRebuild = fullRebuild;
    _pending.Cursor = sceneCursor;
    _pending.DimensionFlags = dimFlags;
    std::copy_n(anchorBlock, 3u, _pending.AnchorBlock);
    std::copy_n(newOrigin, 4u, _pending.OriginCell);
    _pending.UpdatedCells = updatedCells;
    _pending.ReplayedDirtyBoxCount = replayedDirtyBoxes;

    out.Clipmap = clipmapHandle;
    std::copy_n(newOrigin, 4u, out.OriginCell);
    out.AnchorBlock[0] = anchorBlock[0];
    out.AnchorBlock[1] = anchorBlock[1];
    out.AnchorBlock[2] = anchorBlock[2];
    out.AnchorBlock[3] = 0;
    for (uint32_t a = 0u; a < 3u; ++a) {
        out.CameraRel[a] = static_cast<float>(
            double(int64_t(view.camera_block[a]) - int64_t(anchorBlock[a])) +
            double(view.camera_fraction[a]));
    }
    out.CameraRel[3] = -2.0f;
    if (frame.Scene->HasEnvironment()) {
        float activeLightDir[3]{};
        bool trackingSun = false;
        bool trackingMoon = false;
        if (SelectTitanShadowLight(frame.Scene->Environment(), activeLightDir, trackingSun, trackingMoon)) {
            out.CameraRel[3] = activeLightDir[1];
        }
    }
    out.Active = true;
    failGuard.Ok = true;
    return true;
}

}  // namespace luciora
