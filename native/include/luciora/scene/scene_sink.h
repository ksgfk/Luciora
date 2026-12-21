#pragma once

#include <luciora/bridge.h>
#include <array>
#include <unordered_map>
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

    struct Resource {
        luciora_resource_kind Kind;
        uint64_t Capacity;
        uint64_t LastVisit;
    };

    bool IsSlice(const luciora_buffer_slice& slice) const noexcept;
    bool ValidateInstances(const luciora_semantic_draw_desc& draw, const luciora_scene_frame_desc& frame, luciora_scene_stats& next) const noexcept;
    bool ValidateSemantic(const luciora_semantic_draw_desc& draw, const luciora_scene_frame_desc& frame, luciora_scene_stats& next) const noexcept;
    bool ValidateOpaque(const luciora_opaque_draw_desc& draw, const luciora_scene_frame_desc& frame, luciora_scene_stats& next) const noexcept;
    bool IsTexture(luciora_resource_id id) const noexcept;
    bool VisitSlice(luciora_resource_id id, uint64_t offset, uint64_t size, luciora_scene_stats& next) noexcept;
    bool ValidateLayer(const luciora_terrain_layer_desc& layer, uint32_t mask, luciora_scene_stats& next) noexcept;
    luciora_status Reject(const char* reason) noexcept;

    std::vector<luciora_material_desc> _materials{{sizeof(luciora_material_desc), LUCIORA_ARCHETYPE_DEFAULT, LUCIORA_TRANSLUCENCY_NONE,
                                                   LUCIORA_WIND_NONE, 1, 0, 0.04F, 0, 0, 0, 0, 0, 0}};
    std::unordered_map<luciora_resource_id, Resource> _resources;
    std::unordered_map<uint32_t, RigidMesh> _meshes;
    luciora_resource_id _lastId = 0;
    uint64_t _visit = 0;
    luciora_scene_stats _stats{};
};

}  // namespace luciora

struct luciora_scene_sink {
    luciora::SceneSink Scene;
};
