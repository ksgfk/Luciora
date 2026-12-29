#pragma once
#include <luciora/platform.h>
#include <luciora/bridge.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <span>
#include <vector>

namespace luciora {
struct TerrainResourceValidator {
    void* UserData{};
    bool (*CheckSlice)(void* userData, luciora_resource_id id, uint64_t offset, uint64_t size, bool indexBuffer) noexcept {};
    bool (*CheckLive)(void* userData, luciora_resource_id id, bool indexBuffer) noexcept {};
    bool CheckResident360{};
    uint32_t MaxTitanClusterPages{UINT32_MAX};
};

struct TerrainArgument {
    uint32_t Count, Instances, First;
    int32_t BaseVertex;
    uint32_t FirstInstance;
};
static_assert(sizeof(TerrainArgument) == 20);

struct TerrainHeader {
    int32_t Origin[3];
    float Visibility;
    uint32_t Face, Baked, PageSlot;
};
static_assert(sizeof(TerrainHeader) == 28);

struct VisibleLayer {
    const luciora_terrain_section_desc* Section;
    const luciora_terrain_layer_desc* Layer;
    uint32_t Mask;
    uint32_t Order;
};

inline constexpr uint32_t kDirtySectionRemoved = 1u << 0u;
inline constexpr uint32_t kDirtySectionUpdated = 1u << 1u;

struct DirtySectionBox {
    int32_t Origin[3]{};
    uint32_t Flags{};
    float MinLocal[3]{0.0f, 0.0f, 0.0f};
    float MaxLocal[3]{16.0f, 16.0f, 16.0f};

    friend bool operator==(const DirtySectionBox&, const DirtySectionBox&) = default;
};
static_assert(sizeof(DirtySectionBox) == 40);

enum class JournalStatus : uint8_t {
    UpToDate = 0,
    HasDelta = 1,
    OverflowMustRebuild = 2
};

struct DirtyJournalEntry {
    uint64_t Generation{};
    DirtySectionBox Box{};

    friend bool operator==(const DirtyJournalEntry&, const DirtyJournalEntry&) = default;
};
static_assert(sizeof(DirtyJournalEntry) == 48);

struct DirtyJournalCursor {
    uint64_t SceneId{};
    uint64_t Epoch{};
    uint64_t EpochSerial{};
    uint64_t DirtyGeneration{};

    friend bool operator==(const DirtyJournalCursor&, const DirtyJournalCursor&) = default;
};

struct BlockRect2D {
    int32_t MinX{};
    int32_t MinZ{};
    int32_t MaxX{};
    int32_t MaxZ{};

    friend bool operator==(const BlockRect2D&, const BlockRect2D&) = default;
};

// Terrain and rigid geometry share the same camera at each additional depth target.
luciora_world_view_desc DepthView(luciora_world_view_desc view, uint32_t quarterTurns) noexcept;

// Recovers the effective projective optical center in camera-relative world space from P * V
// (including view-bobbing or screen-effect translations baked into projection). Returns false
// for orthographic, reflected, or degenerate projections where point-eye backface culling is invalid.
bool ComputeBackfaceEyeOffset(const luciora_world_view_desc& view, float (&outEye)[3]) noexcept;

// Store adjacent bounds together so each plane can test a block with unit-stride loads.
struct FrustumBlock {
    static constexpr size_t kWidth = 16;
    float Min[3][kWidth], Max[3][kWidth];
};

struct Frustum {
    std::array<std::array<float, 4>, 6> Planes;
    static Frustum From(const luciora_world_view_desc& view) noexcept;
    void Cull(std::span<const FrustumBlock> blocks, std::span<uint32_t> outside) const noexcept;
    bool Intersects(const luciora_terrain_section_desc& section, const luciora_world_view_desc& view) const noexcept;
};

// Section IDs are valid only in the current epoch. Pointers into the table are
// borrowed until the following Apply. No frame may retain them past graph setup.
// Apply validates all inputs before committing so a rejected delta never mutates state.
class VisibleScene final {
public:
    static constexpr size_t kDirtyJournalCapacity = 16384u;

    VisibleScene() noexcept;
    VisibleScene(const VisibleScene&) = delete;
    VisibleScene& operator=(const VisibleScene&) = delete;
    VisibleScene(VisibleScene&&) = delete;
    VisibleScene& operator=(VisibleScene&&) = delete;

    bool Apply(uint64_t epoch, const luciora_world_view_desc& view, std::span<const uint32_t> removed,
               std::span<const luciora_terrain_section_desc> updates, std::span<const uint32_t> visible,
               const TerrainResourceValidator* resources = nullptr);
    std::span<const VisibleLayer> Layers() const noexcept;
    [[nodiscard]] bool EpochChanged() const noexcept;
    [[nodiscard]] uint64_t Epoch() const noexcept;
    [[nodiscard]] uint64_t EpochSerial() const noexcept;
    [[nodiscard]] uint64_t DirtyGeneration() const noexcept;
    [[nodiscard]] DirtyJournalCursor CurrentDirtyCursor() const noexcept;
    [[nodiscard]] std::span<const DirtySectionBox> DirtySections() const noexcept;
    [[nodiscard]] uint64_t OldestJournalGeneration() const noexcept;
    [[nodiscard]] uint64_t MinResumableDirtyGeneration() const noexcept;
    [[nodiscard]] size_t DirtyJournalSize() const noexcept;
    [[nodiscard]] bool DirtyJournalOverflowed() const noexcept;
    // Queries deduplicated/merged dirty boxes covering (cursor.DirtyGeneration, DirtyGeneration()].
    // Clears outBoxes before populating. Returns OverflowMustRebuild whenever the scene is uninitialized,
    // scene/epoch/epochSerial mismatches, cursor.DirtyGeneration > DirtyGeneration(), or required
    // generations were evicted/overflowed from the bounded ring journal.
    [[nodiscard]] JournalStatus QueryDirtyJournal(
        const DirtyJournalCursor& cursor,
        std::pmr::vector<DirtySectionBox>& outBoxes) const;
    void CollectResident(const luciora_world_view_desc& view, luciora_terrain_layer layer,
                         std::pmr::vector<VisibleLayer>& output) const;
    void CollectResidentOrtho(const luciora_world_view_desc& orthoView, uint32_t bucketMask,
                              luciora_terrain_layer layer, std::pmr::vector<VisibleLayer>& output) const;
    void CollectResidentAabb(const int32_t (&minBlock)[3], const int32_t (&maxBlock)[3],
                             uint32_t bucketMask, luciora_terrain_layer layer,
                             std::pmr::vector<VisibleLayer>& output) const;
    // Single-pass query over resident sections intersecting [minY, maxY] and any valid 2D rect in rects.
    // Emits each matching section at most once per output vector in ascending section_id order.
    void CollectResidentRects2D(std::span<const BlockRect2D> rects,
                                int32_t minY,
                                int32_t maxY,
                                uint32_t bucketMask,
                                std::pmr::vector<VisibleLayer>& outSolid,
                                std::pmr::vector<VisibleLayer>& outCutout,
                                std::pmr::memory_resource* scratch = nullptr) const;
    [[nodiscard]] std::span<const luciora_resource_id> TitanResidentClusterHeaps() const noexcept;
    static uint32_t Mask(const luciora_terrain_section_desc& section, const luciora_world_view_desc& view) noexcept;
    static size_t Emit(const VisibleLayer& item, uint32_t firstInstance, std::span<TerrainArgument, LUCIORA_BUCKET_COUNT> output) noexcept;
    static float Visibility(int64_t start, int64_t now, int64_t duration) noexcept;
    static bool Subdraw(const VisibleLayer& item, int32_t baseVertex, TerrainHeader& header) noexcept;

private:
    void RecordDirtyJournal(uint64_t generation, std::span<const DirtySectionBox> boxes) noexcept;

    uint64_t _sceneId{};
    uint64_t _epoch{};
    uint64_t _epochSerial{};
    uint64_t _dirtyGeneration{};
    uint64_t _visit{};
    bool _epochChanged{};
    struct Resident {
        luciora_terrain_section_desc Desc;
        uint32_t Orders[LUCIORA_LAYER_COUNT];
    };
    struct ResidentResourceRef {
        luciora_resource_id Id{};
        uint32_t RefCount{};
    };
    std::vector<Resident> _sections;
    std::vector<VisibleLayer> _visible;
    std::vector<DirtySectionBox> _dirtySections;
    std::vector<DirtyJournalEntry> _dirtyJournal;
    size_t _journalHead{};
    size_t _journalCount{};
    uint64_t _journalEvictedMaxGen{};
    std::vector<ResidentResourceRef> _residentTexelHeaps;
    std::vector<ResidentResourceRef> _residentIndexHeaps;
    std::vector<ResidentResourceRef> _residentTitanHeaps;
    std::vector<luciora_resource_id> _titanClusterHeapIds;
    std::vector<ResidentResourceRef> _scratchTexelHeaps;
    std::vector<ResidentResourceRef> _scratchIndexHeaps;
    std::vector<ResidentResourceRef> _scratchTitanHeaps;
    std::vector<luciora_resource_id> _scratchTitanHeapIds;
    std::vector<uint64_t> _removeStamp;
    std::vector<uint64_t> _upsertStamp;
    std::vector<uint64_t> _visibleStamp;
};
}  // namespace luciora
