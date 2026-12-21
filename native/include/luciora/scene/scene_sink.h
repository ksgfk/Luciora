#pragma once

#include <luciora/bridge.h>
#include <array>
#include <cstddef>
#include <vector>

namespace luciora {

class SceneSink {
public:
    luciora_status Register(luciora_resource_id id, luciora_resource_kind kind, uint64_t capacity);
    luciora_status Unregister(luciora_resource_id id) noexcept;
    luciora_status SetMaterialTable(const luciora_material_desc* materials, uint32_t count);
    luciora_status UpsertRigidMesh(const luciora_rigid_mesh_desc* mesh);
    luciora_status RemoveRigidMesh(uint32_t id) noexcept;
    luciora_status Submit(const luciora_scene_frame_desc* frame) noexcept;
    luciora_status Query(luciora_scene_stats* stats) const noexcept;

private:
    struct RigidMesh {
        uint32_t QuadCount;
        std::array<float, 3> LocalMin;
        std::array<float, 3> LocalMax;
        std::vector<luciora_rigid_vertex_desc> Vertices;
    };

    struct ResourceSlot {
        luciora_resource_id Id;
        luciora_resource_kind Kind;
        uint64_t Capacity;
        uint64_t LastVisit;
    };

    // Resource slots can move between calls. Cache pointers only for the duration of Submit.
    struct ResourceCache {
        using Recent = std::array<ResourceSlot*, 2>;

        SceneSink& Sink;
        Recent Buffers{};
        Recent Textures{};

        ResourceSlot* Find(luciora_resource_id id, Recent& recent) noexcept;
        bool IsTexture(luciora_resource_id id) noexcept;
        ResourceSlot* Slice(const luciora_buffer_slice& slice) noexcept;
        bool VisitBuffer(luciora_resource_id id, luciora_scene_stats& next) noexcept;
    };

    // Resource IDs cannot be recycled and their capacities are immutable. Upsert checks
    // individual ranges once. Visibility only needs liveness and the union of heap IDs.
    struct ResidentSection {
        uint64_t LastVisibleVisit;
        uint64_t LastUpsert;
        int32_t Origin[3];
        float Min[3];
        float Max[3];
        uint32_t SolidFaces;
        uint64_t Faces;
        uint64_t Buckets[6];
        luciora_resource_id Heaps[2 * LUCIORA_LAYER_COUNT + 1];
        uint16_t MaxTagMaterial;
        uint8_t HeapCount;
        uint8_t LayerCount;
        uint8_t ConstantLayers;
        bool IsCompact;
        bool HasTranslucent;
    };

    struct Undo {
        uint32_t Id;
        ResidentSection Previous;
    };

    std::size_t FindSlot(luciora_resource_id id) const noexcept;
    bool DecodeLayer(ResourceCache& resources, const luciora_terrain_layer_desc& layer, ResidentSection& result) const noexcept;
    bool Upsert(ResourceCache& resources, const luciora_terrain_section_desc& section, bool strict, luciora_scene_stats& next);
    bool Visit(ResourceCache& resources, uint32_t id, const luciora_world_view_desc& view, bool strict, luciora_scene_stats& next) noexcept;
    bool ApplyTerrain(const luciora_terrain_scene_desc& terrain, const luciora_world_view_desc& view, bool strict, luciora_scene_stats& next);
    bool ValidateInstances(const luciora_semantic_draw_desc& draw, const luciora_scene_frame_desc& frame, bool strict, luciora_scene_stats& next) const noexcept;
    bool ValidateSemantic(ResourceCache& resources, const luciora_semantic_draw_desc& draw, const luciora_scene_frame_desc& frame, bool strict, luciora_scene_stats& next) const noexcept;
    bool ValidateOpaque(ResourceCache& resources, const luciora_opaque_draw_desc& draw, const luciora_scene_frame_desc& frame, bool strict, luciora_scene_stats& next) const noexcept;
    luciora_status Reject(const char* reason) noexcept;

    std::vector<luciora_material_desc> _materials{{sizeof(luciora_material_desc), LUCIORA_ARCHETYPE_DEFAULT, LUCIORA_TRANSLUCENCY_NONE,
                                                   LUCIORA_WIND_NONE, 1, 0, 0.04F, 0, 0, 0, 0, 0, 0}};
    std::vector<ResourceSlot> _resources = std::vector<ResourceSlot>(64);
    std::size_t _live = 0;
    std::vector<RigidMesh> _meshes;
    std::vector<ResidentSection> _sections;
    std::vector<Undo> _undo;
    uint64_t _errors = 0;
    luciora_resource_id _lastId = 0;
    uint64_t _visit = 0;
    luciora_scene_stats _stats{};
};

}  // namespace luciora

struct luciora_scene_sink {
    luciora::SceneSink Scene;
};
