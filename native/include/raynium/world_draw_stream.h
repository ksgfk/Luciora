#pragma once

#include <cstdint>
#include <span>

#include <radray/runtime/material_tag.h>
#include <radray/types.h>

namespace raynium {
enum class WorldDrawOrigin : uint32_t { Native, Vanilla, OverriddenVanilla, Custom };

struct WorldDrawMetadata {
    uint32_t Queue{};
    uint32_t LayerMask{UINT32_MAX};
    std::span<const radray::MaterialTag> Tags;
    WorldDrawOrigin Origin{};
};

struct OrderedWorldDrawRef {
    enum class Kind { Immediate, Terrain, Instanced, Event };
    Kind Type;
    std::span<const radray::byte> Record;
    WorldDrawMetadata Metadata;
    std::span<const radray::byte> Alternatives;
};

struct WorldDrawStream {
    std::span<const OrderedWorldDrawRef> OrderedItems;
};

struct FilteringSettings {
    uint32_t FirstQueue{}, LastQueue{UINT32_MAX}, LayerMask{UINT32_MAX};
    std::span<const radray::MaterialTag> RequiredTags, ExcludedTags;

    bool Matches(const WorldDrawMetadata& draw, const radray::MaterialTagSet* material) const noexcept {
        if (draw.Queue < FirstQueue || draw.Queue > LastQueue || !(LayerMask & draw.LayerMask)) return false;
        const auto matches = [&](radray::MaterialTag tag) {
            for (auto local : draw.Tags)
                if (local.Key == tag.Key) return local.Value == tag.Value;
            return material && material->Matches(tag.Key, tag.Value);
        };
        for (auto tag : RequiredTags) if (!matches(tag)) return false;
        for (auto tag : ExcludedTags) if (matches(tag)) return false;
        return true;
    }
};
}  // namespace raynium
