#pragma once

#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include <radray/types.h>
#include <raynium/bridge.h>

namespace raynium {
enum WorldQueue : uint32_t {
    Sky = 100,
    SolidTerrain = 200,
    Opaque = 210,
    TranslucentBeforeTerrain = 300,
    TranslucentTerrain = 310,
    TranslucentAfterTerrain = 320,
    Clouds = 330,
    Weather = 340,
    WorldBorder = 350,
    WaterMask = 390,
    OitTerrain = 400,
    OitFeatures = 410,
    OitBorder = 420,
    OitWeather = 430,
    OitClouds = 440,
    Outline = 700,
    SeeThrough = 710,
    AlwaysOnTop = 720,
};

class FilteringSettings final {
public:
    std::optional<rn_world_draw_origin> Include;
    std::optional<rn_world_draw_origin> Exclude;
    std::string_view LightMode;
    bool Accepts(rn_world_draw_origin origin) const noexcept;
};

class WorldDrawList final {
public:
    static std::optional<WorldDrawList> Create(std::span<const rn_ordered_world_item> items, std::pmr::memory_resource& scratch);
    std::span<const rn_ordered_world_item> Queue(uint32_t id) const noexcept;

private:
    static constexpr size_t kQueueCount = 28;
    explicit WorldDrawList(std::pmr::memory_resource& scratch);
    std::pmr::vector<rn_ordered_world_item> _items;
    radray::array<size_t, kQueueCount + 1> _starts{};
};
}  // namespace raynium
