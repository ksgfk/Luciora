#include <raynium/pipeline/world_draw_list.h>

#include <algorithm>

#include <radray/types.h>

namespace raynium {
namespace {
constexpr uint32_t kQueues[]{
    Sky,
    SolidTerrain,
    Opaque,
    TranslucentBeforeTerrain,
    TranslucentTerrain,
    TranslucentAfterTerrain,
    Clouds,
    Weather,
    WorldBorder,
    WaterMask,
    OitTerrain,
    OitFeatures,
    OitBorder,
    OitWeather,
    OitClouds,
    OitTerrain + 100,
    OitFeatures + 100,
    OitBorder + 100,
    OitWeather + 100,
    OitClouds + 100,
    OitTerrain + 200,
    OitFeatures + 200,
    OitBorder + 200,
    OitWeather + 200,
    OitClouds + 200,
    Outline,
    SeeThrough,
    AlwaysOnTop,
};

size_t QueueIndex(uint32_t id) noexcept {
    const auto found = std::ranges::lower_bound(kQueues, id);
    return found != std::end(kQueues) && *found == id ? size_t(found - kQueues) : std::size(kQueues);
}
}  // namespace

bool FilteringSettings::Accepts(rn_world_draw_origin origin) const noexcept {
    return (!Include || *Include == origin) && (!Exclude || *Exclude != origin);
}

WorldDrawList::WorldDrawList(std::pmr::memory_resource& scratch) : _items(&scratch) {}

std::optional<WorldDrawList> WorldDrawList::Create(std::span<const rn_ordered_world_item> items, std::pmr::memory_resource& scratch) {
    static_assert(std::size(kQueues) == kQueueCount);
    WorldDrawList list(scratch);
    if (items.empty()) return list;
    radray::array<size_t, kQueueCount> counts{};
    for (const auto& item : items) {
        const auto index = QueueIndex(item.queue);
        if (index == counts.size()) return {};
        ++counts[index];
    }
    list._items.resize(items.size());
    radray::array<size_t, kQueueCount> cursors{};
    size_t consumed = 0;
    for (size_t i = 0; i < counts.size(); ++i) {
        cursors[i] = consumed;
        list._starts[i] = consumed;
        consumed += counts[i];
    }
    list._starts[kQueueCount] = consumed;
    for (const auto& item : items) list._items[cursors[QueueIndex(item.queue)]++] = item;
    return list;
}

std::span<const rn_ordered_world_item> WorldDrawList::Queue(uint32_t id) const noexcept {
    const auto index = QueueIndex(id);
    if (index == kQueueCount) return {};
    const auto start = _starts[index];
    return std::span{_items}.subspan(start, _starts[index + 1] - start);
}
}  // namespace raynium
