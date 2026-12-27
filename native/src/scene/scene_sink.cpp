#include "scene/scene_sink.h"
#include "core/terrain_packer.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>

namespace luciora {
namespace {

template <std::size_t N>
bool Finite(const float (&values)[N]) noexcept {
    for (float v : values) {
        if (!std::isfinite(v)) return false;
    }
    return true;
}

bool Bounds(const float (&lo)[3], const float (&hi)[3]) noexcept {
    return Finite(lo) && Finite(hi) && lo[0] <= hi[0] && lo[1] <= hi[1] && lo[2] <= hi[2];
}

bool ValidTemporalPolicy(const luciora_semantic_draw_desc& draw, bool reactive) noexcept {
    if (draw.flags & LUCIORA_SEMANTIC_INLINE_GLINT) return draw.temporal_policy == LUCIORA_REACTIVE;
    if (draw.domain == LUCIORA_VIEW_MODEL) {
        return draw.temporal_policy == LUCIORA_POST_TEMPORAL || (reactive && draw.temporal_policy == LUCIORA_REACTIVE);
    }
    return draw.temporal_policy == LUCIORA_REACTIVE ||
           (draw.temporal_policy == LUCIORA_STABLE && !reactive && draw.geometry_kind == LUCIORA_GEOMETRY_RIGID_INSTANCES);
}

bool ContainsParticle(const luciora_semantic_draw_desc& draw, const luciora_particle_instance_desc& particle) noexcept {
    if (!Finite(particle.pos_scale) || !Finite(particle.rotation_quat) || !Finite(particle.uv_rect)) return false;
    const auto& q = particle.rotation_quat;
    const double x = q[0], y = q[1], z = q[2], w = q[3];
    const double norm = x * x + y * y + z * z + w * w;
    if (norm == 0) return false;
    // Project the two rotated half axes, including normalization as in Quaternionf.transform.
    const double extent[] = {std::abs(w * w + x * x - y * y - z * z) + std::abs(2 * (x * y - w * z)),
                             std::abs(2 * (x * y + w * z)) + std::abs(w * w - x * x + y * y - z * z),
                             std::abs(2 * (x * z - w * y)) + std::abs(2 * (y * z + w * x))};
    for (unsigned i = 0; i < 3; ++i) {
        const double radius = extent[i] * std::abs(particle.pos_scale[3]) / norm;
        if (draw.aabb_min[i] > static_cast<float>(particle.pos_scale[i] - radius) ||
            draw.aabb_max[i] < static_cast<float>(particle.pos_scale[i] + radius)) return false;
    }
    return true;
}

bool ValidView(const luciora_world_view_desc& view) noexcept {
    for (float fraction : view.camera_fraction) {
        if (!(fraction >= 0 && fraction < 1)) return false;
    }
    return view.struct_size == sizeof(view) && view.use_improved_transparency <= 1 &&
           std::isfinite(view.partial_tick) && Finite(view.projection) && Finite(view.view_rotation) &&
           Finite(view.inv_view_rotation) && Finite(view.fog_color) && Finite(view.fog_distances);
}

bool ValidDirectionOrZero(const float (&dir)[3]) noexcept {
    if (!Finite(dir)) return false;
    const double normSq = double(dir[0]) * dir[0] + double(dir[1]) * dir[1] + double(dir[2]) * dir[2];
    return normSq == 0.0 || std::abs(std::sqrt(normSq) - 1.0) <= 0.02;
}

bool ValidEnvironment(const luciora_environment_desc& env) noexcept {
    if (env.struct_size != sizeof(env) || env.reserved != 0 || (env.dimension_flags & ~0xfu) != 0 ||
        env.camera_medium > LUCIORA_MEDIUM_POWDER_SNOW || env.has_temporal_history > 1) return false;
    if (!ValidDirectionOrZero(env.sun_direction) || !ValidDirectionOrZero(env.moon_direction) ||
        !Finite(env.sky_base_color) || !std::isfinite(env.celestial_angle) ||
        !(env.rain_level >= 0.0f && env.rain_level <= 1.0f) ||
        !(env.thunder_level >= 0.0f && env.thunder_level <= 1.0f) ||
        !Finite(env.unjittered_projection) || !Finite(env.prev_unjittered_projection) ||
        !Finite(env.prev_view_rotation) || !Finite(env.prev_camera_delta) || !Finite(env.jitter_ndc)) return false;
    return true;
}

bool ValidExtensions(const luciora_scene_extension_desc* extensions, uint32_t count) noexcept {
    if (!count) return true;
    if (!extensions || reinterpret_cast<uintptr_t>(extensions) % alignof(luciora_scene_extension_desc) != 0) return false;
    uint32_t seenMask = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const auto& ext = extensions[i];
        if (ext.flags != 0 || !ext.data) return false;
        switch (ext.tag) {
            case LUCIORA_SCENE_EXT_ENVIRONMENT:
                if ((seenMask & 1u) != 0 || ext.byte_size != sizeof(luciora_environment_desc) ||
                    reinterpret_cast<uintptr_t>(ext.data) % alignof(luciora_environment_desc) != 0 ||
                    !ValidEnvironment(*static_cast<const luciora_environment_desc*>(ext.data))) return false;
                seenMask |= 1u;
                break;
            default:
                return false;
        }
    }
    return true;
}

constexpr uint32_t kMaxSectionId = 1u << 20;
constexpr uint32_t kMaxMeshId = 1u << 20;

constexpr uint64_t ResourceHash(luciora_resource_id id) noexcept {
    const auto mixed = id * 0x9e3779b97f4a7c15ULL;
    return mixed ^ (mixed >> 32);
}

bool Empty(const luciora_buffer_slice& slice) noexcept {
    return !slice.resource_id && !slice.byte_offset && !slice.byte_size;
}

bool IndexRange(const luciora_buffer_slice& slice, uint32_t stride, uint32_t first, uint32_t count) noexcept {
    return (stride == 2 || stride == 4) && slice.byte_offset % stride == 0 &&
           (uint64_t{first} + count) * stride <= slice.byte_size;
}

bool Rect(const int32_t (&area)[4]) noexcept {
    return area[0] >= 0 && area[1] >= 0 && area[2] > 0 && area[3] > 0;
}

template <class T>
bool Array(const T* ptr, uint32_t count, uint64_t bytes) noexcept {
    return (!count || ptr) && reinterpret_cast<uintptr_t>(ptr) % alignof(T) == 0 && bytes == count * sizeof(T);
}

template <class T>
bool InstanceStream(const T* ptr, uint64_t bytes) noexcept {
    const auto count = bytes / sizeof(T);
    return count <= UINT32_MAX && Array(ptr, static_cast<uint32_t>(count), bytes);
}

}  // namespace

luciora_status SceneSink::Reject(const char* reason) noexcept {
    ++_errors;
    std::fprintf(stderr, "[Luciora] Scene validation failed: %s\n", reason);
    return LUCIORA_STATUS_FAILED;
}

luciora_status SceneSink::Register(luciora_resource_id id, luciora_resource_kind kind, uint64_t capacity) {
    if (id <= _lastId || (kind != LUCIORA_RESOURCE_BUFFER && kind != LUCIORA_RESOURCE_TEXTURE) ||
        (kind == LUCIORA_RESOURCE_TEXTURE && capacity != 0)) {
        return Reject("invalid resource registration or recycled ID");
    }
    if ((_live + 1) * 2 > _resources.size()) {
        std::vector<ResourceSlot> previous(_resources.size() * 2);
        previous.swap(_resources);
        for (const auto& slot : previous) {
            if (slot.Id) _resources[FindSlot(slot.Id)] = slot;
        }
    }
    _resources[FindSlot(id)] = {id, kind, capacity, 0};
    ++_live;
    _lastId = id;
    return LUCIORA_STATUS_OK;
}

luciora_status SceneSink::Unregister(luciora_resource_id id) noexcept {
    auto hole = FindSlot(id);
    if (!id || !_resources[hole].Id) return Reject("unknown resource ID");
    const auto mask = _resources.size() - 1;
    // Close the probe chain without tombstones. Move only keys whose search crosses the hole.
    for (auto i = (hole + 1) & mask; _resources[i].Id; i = (i + 1) & mask) {
        const auto home = ResourceHash(_resources[i].Id) & mask;
        if (((hole - home) & mask) < ((i - home) & mask)) {
            _resources[hole] = _resources[i];
            hole = i;
        }
    }
    _resources[hole] = {};
    --_live;
    return LUCIORA_STATUS_OK;
}

std::size_t SceneSink::FindSlot(luciora_resource_id id) const noexcept {
    const auto mask = _resources.size() - 1;
    auto i = ResourceHash(id) & mask;
    while (_resources[i].Id && _resources[i].Id != id) i = (i + 1) & mask;
    return i;
}

luciora_status SceneSink::SetMaterialTable(const luciora_material_desc* materials, uint32_t count) {
    if (!count || count > UINT16_MAX || !materials || reinterpret_cast<uintptr_t>(materials) % alignof(luciora_material_desc) != 0 ||
        materials[0].struct_size != sizeof(*materials) || materials[0].archetype != LUCIORA_ARCHETYPE_DEFAULT) return Reject("invalid material table");
    constexpr auto kUnit = [](float value) { return value >= 0 && value <= 1; };
    for (uint32_t i = 0; i < count; ++i) {
        const auto& m = materials[i];
        if (m.struct_size != sizeof(m) || m.archetype > LUCIORA_ARCHETYPE_SLIME || m.translucency_family > LUCIORA_TRANSLUCENT_SURFACE ||
            m.wind_mode > LUCIORA_WIND_HANGING || !kUnit(m.roughness) || !kUnit(m.metallic) || !kUnit(m.reflectance) ||
            !std::isfinite(m.emission) || m.emission < 0 || !kUnit(m.porosity) || !kUnit(m.subsurface) || !kUnit(m.upward_normal_weight) ||
            !std::isfinite(m.wind_strength) || m.wind_strength < 0 || !kUnit(m.reactive_weight)) return Reject("invalid material descriptor");
    }
    _materials.assign(materials, materials + count);
    return LUCIORA_STATUS_OK;
}

luciora_status SceneSink::UpsertRigidMesh(const luciora_rigid_mesh_desc* mesh) {
    if (!mesh || mesh->struct_size != sizeof(*mesh) || !mesh->mesh_id || mesh->mesh_id > kMaxMeshId || !mesh->quad_count ||
        mesh->quad_count > UINT32_MAX / 6 || mesh->reserved || !Bounds(mesh->local_min, mesh->local_max)) {
        return Reject("invalid rigid mesh");
    }
    const auto count = mesh->quad_count * 4;
    const auto* vertices = mesh->vertices;
    if (!Array(vertices, count, mesh->vertex_bytes)) return Reject("invalid rigid vertex array");

    auto low = std::to_array(vertices[0].position);
    auto high = low;
    for (uint32_t i = 0; i < count; ++i) {
        const auto& v = vertices[i];
        if (!Finite(v.position) || !Finite(v.normal) || !Finite(v.uv)) return Reject("nonfinite rigid vertex");
        const double x = v.normal[0], y = v.normal[1], z = v.normal[2];
        if (x * x + y * y + z * z == 0) return Reject("zero rigid normal");
        for (unsigned axis = 0; axis < 3; ++axis) {
            low[axis] = std::min(low[axis], v.position[axis]);
            high[axis] = std::max(high[axis], v.position[axis]);
        }
    }
    if (low != std::to_array(mesh->local_min) || high != std::to_array(mesh->local_max)) return Reject("rigid mesh bounds mismatch");
    if (mesh->mesh_id >= _meshes.size()) _meshes.resize(mesh->mesh_id + 1);
    _meshes[mesh->mesh_id] = {mesh->quad_count, low, high, {vertices, vertices + count}};
    return LUCIORA_STATUS_OK;
}

luciora_status SceneSink::RemoveRigidMesh(uint32_t id) noexcept {
    if (id >= _meshes.size() || !_meshes[id].QuadCount) return Reject("unknown rigid mesh");
    _meshes[id] = {};
    return LUCIORA_STATUS_OK;
}

SceneSink::ResourceSlot* SceneSink::ResourceCache::Find(luciora_resource_id id, Recent& recent) noexcept {
    if (recent[0] && recent[0]->Id == id) return recent[0];
    auto* slot = recent[1];
    if (!slot || slot->Id != id) {
        slot = &Sink._resources[Sink.FindSlot(id)];
        if (!slot->Id) return nullptr;
    }
    recent[1] = recent[0];
    recent[0] = slot;
    return slot;
}

bool SceneSink::ResourceCache::IsTexture(luciora_resource_id id) noexcept {
    const auto* slot = Find(id, Textures);
    return slot && slot->Kind == LUCIORA_RESOURCE_TEXTURE;
}

SceneSink::ResourceSlot* SceneSink::ResourceCache::Slice(const luciora_buffer_slice& slice) noexcept {
    auto* slot = Find(slice.resource_id, Buffers);
    if (!slot || slot->Kind != LUCIORA_RESOURCE_BUFFER || !slice.byte_size ||
        slice.byte_offset > slot->Capacity || slice.byte_size > slot->Capacity - slice.byte_offset) return nullptr;
    return slot;
}

bool SceneSink::ResourceCache::VisitBuffer(luciora_resource_id id, luciora_scene_stats& next) noexcept {
    auto* slot = Find(id, Buffers);
    if (!slot) return false;
    // Upserts may have warmed the cache, but only visible slices count as heaps.
    if (slot->LastVisit != Sink._visit) {
        slot->LastVisit = Sink._visit;
        ++next.heap_count;
    }
    return true;
}

bool SceneSink::DecodeLayer(ResourceCache& resources, const luciora_terrain_layer_desc& layer, ResidentSection& result) const noexcept {
    const uint64_t faces = layer.face_count;
    const uint64_t indices = layer.index_count;
    const luciora_buffer_slice vertex{layer.heap_resource_id, layer.byte_offset, layer.byte_size};
    const uint64_t headers = faces * 32;
    const bool packed = layer.format == LUCIORA_TERRAIN_VANILLA_PACKED;
    const bool slim = layer.format == LUCIORA_TERRAIN_VANILLA_SLIM;
    const bool titan = layer.format == LUCIORA_TERRAIN_TITAN_CLUSTER_SOA;
    const bool validLayout =
        (packed && layer.byte_size > headers && (layer.byte_size - headers) % 128 == 0 &&
         (layer.byte_size - headers) / 128 <= faces && layer.baked_texel_offset == (layer.byte_offset + headers) / 16) ||
        (slim && layer.byte_size == faces * 80 && layer.baked_texel_offset == 0) ||
        (titan && faces <= kTitanMaxFacesPerLayer && layer.byte_size % 16 == 0 &&
         layer.baked_texel_offset == (layer.byte_offset + faces * (kTitanHotQuadBytes + kTitanColdQuadBytes)) / 16 &&
         layer.byte_size >= TitanMinLayerBytes(layer.face_count) &&
         layer.byte_size <= TitanMaxLayerBytes(layer.layer, layer.face_count));
    if (!faces || layer.reserved || !resources.Slice(vertex) || !validLayout ||
        layer.byte_offset % 16 || layer.face_texel_offset != layer.byte_offset / 16) return false;

    const luciora_buffer_slice index{layer.index_resource_id, layer.index_byte_offset, layer.index_byte_size};
    const bool translucent = layer.layer == LUCIORA_TRANSLUCENT;
    if (indices != faces * 6) return false;
    if (!Empty(index)) {
        if (!translucent || !indices || indices % 6 || (index.byte_size != indices * 2 && index.byte_size != indices * 4) ||
            index.byte_offset % (index.byte_size / indices) || !resources.Slice(index)) return false;
    } else if (translucent) {
        return false;
    }
    // Only the translucent layer can have an index slice. The three layers have
    // at most one vertex resource each.
    const auto add = [&](luciora_resource_id id) {
        for (uint8_t i = 0; i < result.HeapCount; ++i) {
            if (result.Heaps[i] == id) return;
        }
        result.Heaps[result.HeapCount++] = id;
    };
    add(vertex.resource_id);
    if (index.resource_id) add(index.resource_id);
    result.Faces += faces;
    if (layer.layer == LUCIORA_SOLID) result.SolidFaces = layer.face_count;
    if (translucent) result.HasTranslucent = true;
    uint64_t cursor = 0;
    for (unsigned i = 0; i < LUCIORA_BUCKET_COUNT; ++i) {
        const auto& range = layer.buckets[i];
        if (range.start_quad != cursor || (translucent && i != 6 && range.quad_count)) return false;
        if (i < 6) result.Buckets[i] += range.quad_count;
        cursor += range.quad_count;
    }
    return cursor == faces;
}

bool SceneSink::Upsert(ResourceCache& resources, const luciora_terrain_section_desc& section, bool strict, luciora_scene_stats& next) {
    const auto id = section.section_id;
    if (!id || id > kMaxSectionId || section.struct_size != sizeof(section) || !section.layer_count ||
        section.layer_count > LUCIORA_LAYER_COUNT || (strict && !Bounds(section.min_xyz, section.max_xyz))) return false;
    if (id >= _sections.size()) _sections.resize(id + 1);
    auto& resident = _sections[id];
    if (resident.LastUpsert == _visit) return false;
    _undo.push_back({id, resident});
    if (!resident.LayerCount) ++next.resident_sections;
    resident = {};
    resident.LastUpsert = _visit;
    resident.LayerCount = static_cast<uint8_t>(section.layer_count);
    for (unsigned i = 0; i < 3; ++i) {
        resident.Origin[i] = section.origin[i];
        resident.Min[i] = section.min_xyz[i];
        resident.Max[i] = section.max_xyz[i];
        resident.IsCompact |= section.max_xyz[i] - section.min_xyz[i] < 16;
    }
    uint32_t used = 0;
    for (uint32_t j = 0; j < section.layer_count; ++j) {
        const auto& layer = section.layers[j];
        if (layer.struct_size != sizeof(layer) || layer.layer >= LUCIORA_LAYER_COUNT ||
            (used & (1u << layer.layer)) || !DecodeLayer(resources, layer, resident)) return false;
        used |= 1u << layer.layer;
    }
    return true;
}

bool SceneSink::Visit(ResourceCache& resources, uint32_t id, const luciora_world_view_desc& view, bool strict, luciora_scene_stats& next) noexcept {
    if (!id || id >= _sections.size()) return false;
    auto& section = _sections[id];
    if (!section.LayerCount || section.LastVisibleVisit == _visit) return false;
    section.LastVisibleVisit = _visit;
    if (strict && !Bounds(section.Min, section.Max)) return false;
    next.compact_sections += section.IsCompact;
    uint32_t mask = 1u << 6;
    for (unsigned axis = 0; axis < 3; ++axis) {
        const double camera = static_cast<double>(view.camera_block[axis]) - section.Origin[axis] + view.camera_fraction[axis];
        if (camera >= section.Min[axis]) mask |= 1u << (axis * 2);
        if (camera <= section.Max[axis]) mask |= 2u << (axis * 2);
    }
    for (uint8_t i = 0; i < section.HeapCount; ++i) {
        if (!resources.VisitBuffer(section.Heaps[i], next)) return false;
    }
    next.face_count += section.Faces;
    next.solid_faces += section.SolidFaces;
    if (section.SolidFaces) next.visible_bucket_mask |= mask;
    next.translucent_sections += section.HasTranslucent;
    for (unsigned j = 0; j < 6; ++j) {
        if (!(mask & (1u << j))) next.culled_faces += section.Buckets[j];
    }
    return true;
}

bool SceneSink::ApplyTerrain(const luciora_terrain_scene_desc& terrain, const luciora_world_view_desc& view, bool strict, luciora_scene_stats& next) {
    ResourceCache resources{*this};
    _undo.reserve(static_cast<std::size_t>(terrain.removed_section_count) + terrain.upserted_section_count);
    for (uint32_t i = 0; i < terrain.removed_section_count; ++i) {
        const auto id = terrain.removed_section_ids[i];
        if (!id || id >= _sections.size() || !_sections[id].LayerCount) return false;
        _undo.push_back({id, _sections[id]});
        _sections[id].LayerCount = 0;
        --next.resident_sections;
    }
    for (uint32_t i = 0; i < terrain.upserted_section_count; ++i) {
        if (!Upsert(resources, terrain.upserted_sections[i], strict, next)) return false;
    }
    for (uint32_t i = 0; i < terrain.visible_section_count; ++i) {
        if (!Visit(resources, terrain.visible_section_ids[i], view, strict, next)) return false;
    }
    return true;
}

bool SceneSink::ValidateInstances(const luciora_semantic_draw_desc& draw, const luciora_scene_frame_desc& frame, bool strict, luciora_scene_stats& next) const noexcept {
    if (!draw.instance_count || !(draw.flags & LUCIORA_SEMANTIC_HAS_BOUNDS) || !Empty(draw.vertex_slice) ||
        draw.vertex_stride || draw.vertex_count || draw.index_count || draw.first_index || draw.base_vertex) return false;
    const uint64_t end = uint64_t{draw.first_instance} + draw.instance_count;
    uint64_t quads = 0;
    bool reactive = _materials[draw.material_id].reactive_weight > 0;
    if (draw.geometry_kind == LUCIORA_GEOMETRY_RIGID_INSTANCES) {
        if (end > frame.rigid_instance_bytes / sizeof(luciora_rigid_instance_desc)) return false;
        for (uint64_t i = draw.first_instance; i < end; ++i) {
            const auto& instance = frame.rigid_instances[i];
            if (instance.mesh_id >= _meshes.size() || !_meshes[instance.mesh_id].QuadCount || instance.material_id >= _materials.size()) return false;
            if (instance.material_id) ++next.tagged_rigid_instances;
            quads += _meshes[instance.mesh_id].QuadCount;
            if (!strict) continue;
            if (instance.has_prev_matrix > 1 ||
                !Finite(instance.world_rel_matrix) || !Finite(instance.prev_world_rel_matrix) || !Finite(instance.uv_rect) ||
                !Bounds(instance.aabb_min, instance.aabb_max)) return false;
            if (!instance.has_prev_matrix && (draw.temporal_policy == LUCIORA_STABLE ||
                                              !std::equal(instance.world_rel_matrix, instance.world_rel_matrix + 16, instance.prev_world_rel_matrix))) return false;
            for (unsigned axis = 0; axis < 3; ++axis) {
                if (draw.aabb_min[axis] > instance.aabb_min[axis] || draw.aabb_max[axis] < instance.aabb_max[axis]) return false;
            }
            reactive |= _materials[instance.material_id].reactive_weight > 0;
        }
        next.rigid_instance_quads += quads;
    } else if (draw.geometry_kind == LUCIORA_GEOMETRY_PARTICLE_INSTANCES) {
        if (draw.vertex_layout != LUCIORA_VERTEX_PARTICLE || end > frame.particle_instance_bytes / sizeof(luciora_particle_instance_desc)) return false;
        if (strict) {
            for (uint64_t i = draw.first_instance; i < end; ++i) {
                if (!ContainsParticle(draw, frame.particle_instances[i])) return false;
            }
        }
        quads = draw.instance_count;
        next.particle_instance_quads += quads;
    } else {
        return false;
    }
    if (!strict) return true;
    if (!ValidTemporalPolicy(draw, reactive)) return false;
    return quads <= UINT32_MAX / 6 && (Empty(draw.index_slice) ||
                                       IndexRange(draw.index_slice, draw.index_stride, draw.source_first_vertex / 4 * 6, static_cast<uint32_t>(quads * 6)));
}

bool SceneSink::ValidateSemantic(ResourceCache& resources, const luciora_semantic_draw_desc& draw, const luciora_scene_frame_desc& frame, bool strict, luciora_scene_stats& next) const noexcept {
    const bool exact = draw.geometry_kind == LUCIORA_GEOMETRY_RIGID_INSTANCES || draw.material_id != 0;
    const uint32_t expected = LUCIORA_CAP_SHADER_REPLACEABLE | LUCIORA_CAP_VERTEX_POSITION_KNOWN |
                              (exact ? LUCIORA_CAP_EXACT_PRIMITIVE_MATERIAL : 0u) |
                              (draw.temporal_policy == LUCIORA_STABLE ? LUCIORA_CAP_MOTION_HISTORY : 0u);
    if (draw.capability_flags != expected || draw.struct_size != sizeof(draw) || (draw.domain != LUCIORA_WORLD_LIT && draw.domain != LUCIORA_VIEW_MODEL) ||
        (draw.domain == LUCIORA_VIEW_MODEL && !frame.has_view_model) ||
        draw.flags & ~31u || draw.material_id >= _materials.size()) return false;
    if (strict && (draw.vertex_layout > LUCIORA_VERTEX_ENTITY_GLINT_SPECIAL || draw.alpha_mode > LUCIORA_ALPHA_TRANSLUCENT ||
                   !(draw.alpha_cutoff >= 0 && draw.alpha_cutoff <= 1) || !(draw.glint_alpha >= 0 && draw.glint_alpha <= 1) ||
                   !Finite(draw.world_rel_matrix) || !Finite(draw.color_modulator) ||
                   !Finite(draw.glint_texture_matrix))) return false;

    const bool glint = (draw.flags & LUCIORA_SEMANTIC_INLINE_GLINT) != 0;
    const bool dissolve = (draw.flags & LUCIORA_SEMANTIC_DISSOLVING) != 0;
    if ((glint && dissolve) ||
        (glint || dissolve) != (draw.aux_texture != 0) || !resources.IsTexture(draw.albedo_texture) ||
        (draw.overlay_texture && !resources.IsTexture(draw.overlay_texture)) || (draw.lightmap_texture && !resources.IsTexture(draw.lightmap_texture)) ||
        (draw.aux_texture && !resources.IsTexture(draw.aux_texture))) return false;
    if (draw.material_id) ++next.tagged_semantic_draws;
    if (strict && (draw.flags & LUCIORA_SEMANTIC_HAS_BOUNDS) && !Bounds(draw.aabb_min, draw.aabb_max)) return false;
    if (Empty(draw.index_slice)) {
        if (draw.index_stride || draw.source_first_vertex) return false;
    } else if (!resources.Slice(draw.index_slice) || draw.source_first_vertex % 4 || draw.source_first_vertex / 4 > UINT32_MAX / 6) {
        return false;
    }
    if (glint) ++next.inline_glint_draws;
    ++next.domain_draws[draw.domain];
    if (draw.geometry_kind != LUCIORA_GEOMETRY_VERTEX_SLICE) return ValidateInstances(draw, frame, strict, next);
    if (!resources.Slice(draw.vertex_slice)) return false;
    next.fallback_slice_quads += draw.index_count / 6;
    if (!strict) return true;
    if (!ValidTemporalPolicy(draw, _materials[draw.material_id].reactive_weight > 0)) return false;
    if (draw.first_instance || draw.instance_count || draw.index_count % 6) return false;
    // ENTITY, NEW_ENTITY, BLOCK, PARTICLE, POSITION_COLOR_TEX_LIGHT, ENTITY_GLINT_SPECIAL.
    constexpr uint32_t kStrides[] = {36, 36, 28, 28, 28, 44};
    if (!draw.vertex_count || draw.vertex_stride != kStrides[draw.vertex_layout] || !draw.index_count ||
        uint64_t{draw.vertex_count} * draw.vertex_stride > draw.vertex_slice.byte_size ||
        (draw.base_vertex >= 0 && static_cast<uint32_t>(draw.base_vertex) >= draw.vertex_count)) return false;
    if (Empty(draw.index_slice)) {
        if (draw.index_stride || draw.first_index % 6 || draw.index_count % 6 || draw.base_vertex < 0 ||
            (uint64_t{draw.first_index} + draw.index_count) / 6 * 4 + draw.base_vertex > draw.vertex_count) return false;
    } else if (!IndexRange(draw.index_slice, draw.index_stride, draw.first_index, draw.index_count) ||
               !IndexRange(draw.index_slice, draw.index_stride, draw.source_first_vertex / 4 * 6, draw.index_count)) {
        return false;
    }
    return true;
}

bool SceneSink::ValidateOpaque(ResourceCache& resources, const luciora_opaque_draw_desc& draw, const luciora_scene_frame_desc& frame, bool strict, luciora_scene_stats& next) const noexcept {
    if (draw.struct_size != sizeof(draw) || (draw.capability_flags != LUCIORA_CAP_DRAW_PASSTHROUGH && draw.capability_flags != (LUCIORA_CAP_SAFE_CANVAS_WRAP | (draw.world_projection_slot_mask ? LUCIORA_CAP_JITTER_REDIRECT : 0u))) || !draw.pipeline_id ||
        (draw.domain != LUCIORA_WORLD_VFX && draw.domain != LUCIORA_WORLD_UI && draw.domain != LUCIORA_VIEW_MODEL) ||
        (draw.domain == LUCIORA_VIEW_MODEL && !frame.has_view_model) ||
        draw.flags & ~7u || !Array(draw.bindings, draw.binding_count, draw.binding_bytes) ||
        (draw.push_constant_bytes && !draw.push_constants)) return false;
    if (strict && ((draw.temporal_policy != LUCIORA_REACTIVE && draw.temporal_policy != LUCIORA_POST_TEMPORAL) ||
                   (draw.domain == LUCIORA_WORLD_VFX && draw.temporal_policy != LUCIORA_REACTIVE) ||
                   draw.depth_test > 1 || draw.depth_write > 1 || draw.has_depth_bias > 1 || draw.depth_compare > 7 ||
                   draw.blend_mode > LUCIORA_BLEND_OTHER || !Rect(draw.viewport) ||
                   ((draw.flags & LUCIORA_SCISSOR) && !Rect(draw.scissor)) || draw.oit_stage > 3 ||
                   (draw.oit_stage && !frame.view.use_improved_transparency))) return false;
    for (const auto& slice : draw.vertex_slices) {
        if (!Empty(slice) && !resources.Slice(slice)) return false;
    }
    const bool indexed = (draw.flags & LUCIORA_INDEXED) != 0;
    const bool indirect = (draw.flags & LUCIORA_INDIRECT) != 0;
    if (!draw.draw_count) return false;
    if (indirect) {
        if (!resources.Slice(draw.indirect_slice) || draw.indirect_slice.byte_offset % 4 ||
            draw.indirect_slice.byte_size < uint64_t{draw.draw_count} * (indexed ? 20 : 16)) return false;
    } else if (!Empty(draw.indirect_slice) || draw.draw_count != 1 || !draw.element_count || !draw.instance_count) {
        return false;
    }
    if (indexed) {
        if (!resources.Slice(draw.index_slice) || (strict && !IndexRange(draw.index_slice, draw.index_stride, draw.first_element, draw.element_count))) return false;
    } else if (draw.index_stride || !Empty(draw.index_slice)) {
        return false;
    }
    next.world_projection_matches += std::popcount(draw.world_projection_slot_mask);
    if (draw.oit_stage) ++next.oit_draws;
    ++next.domain_draws[draw.domain];
    if (!strict) return true;
    uint32_t mask = 0;
    bool input = false;
    for (uint32_t i = 0; i < draw.binding_count; ++i) {
        const auto& binding = draw.bindings[i];
        const auto& slice = binding.resource;
        if (binding.struct_size != sizeof(binding) || binding.kind > LUCIORA_SUBPASS_INPUT ||
            (i && binding.slot <= draw.bindings[i - 1].slot)) return false;
        if (binding.kind == LUCIORA_UNIFORM_BUFFER || binding.kind == LUCIORA_TEXEL_BUFFER) {
            if (!resources.Slice(slice) || binding.sampler_id) return false;
            const auto& projection = frame.world_projection;
            if (binding.kind == LUCIORA_UNIFORM_BUFFER && slice.resource_id == projection.resource_id &&
                slice.byte_offset == projection.byte_offset && slice.byte_size == projection.byte_size) {
                if (binding.slot >= 32) return false;
                mask |= 1u << binding.slot;
            }
        } else {
            if (!resources.IsTexture(slice.resource_id) || slice.byte_offset || slice.byte_size ||
                (binding.kind == LUCIORA_SAMPLED_TEXTURE) != (binding.sampler_id != 0)) return false;
            input |= binding.kind == LUCIORA_SUBPASS_INPUT;
        }
    }
    return draw.world_projection_slot_mask == mask && (draw.oit_stage <= 1 || input);
}

luciora_status SceneSink::Submit(const luciora_scene_frame_desc* frame) noexcept {
    if (!frame || reinterpret_cast<uintptr_t>(frame) % alignof(luciora_scene_frame_desc) || frame->struct_size != sizeof(*frame) ||
        frame->flags & ~1u || frame->reserved || frame->extension_reserved || frame->view.struct_size != sizeof(frame->view)) return Reject("invalid frame header");
    if (!ValidExtensions(frame->extensions, frame->extension_count)) return Reject("invalid scene extensions");
#ifndef NDEBUG
    const bool strict = true;
#else
    const bool strict = (frame->flags & LUCIORA_FRAME_VALIDATE) != 0;
#endif
    ResourceCache resources{*this};
    if (frame->has_view_model > 1 || (strict && !Finite(frame->view_model_projection)) ||
        !Array(frame->semantic_draws, frame->semantic_draw_count, frame->semantic_bytes) ||
        !InstanceStream(frame->rigid_instances, frame->rigid_instance_bytes) ||
        !InstanceStream(frame->particle_instances, frame->particle_instance_bytes) ||
        !Array(frame->opaque_draws, frame->opaque_draw_count, frame->opaque_bytes) ||
        (Empty(frame->world_projection) ? frame->semantic_draw_count || frame->opaque_draw_count
                                        : !resources.Slice(frame->world_projection) || frame->world_projection.byte_size < 64)) return Reject("invalid frame");
    if (strict && !ValidView(frame->view)) {
        const auto& v = frame->view;
        std::fprintf(stderr, "[Luciora] View size=%u projection=%d rotation=%d inverse=%d camera=%g,%g,%g fog=%d distances=%g,%g,%g,%g tick=%g improved=%u\n",
                     v.struct_size, Finite(v.projection), Finite(v.view_rotation), Finite(v.inv_view_rotation),
                     v.camera_fraction[0], v.camera_fraction[1], v.camera_fraction[2], Finite(v.fog_color),
                     v.fog_distances[0], v.fog_distances[1], v.fog_distances[2], v.fog_distances[3], v.partial_tick, v.use_improved_transparency);
        return Reject("invalid view");
    }
    if (frame->pre_world_uploads != 1 || frame->world_extracted != 1 ||
        (frame->terrain_upload_phase != LUCIORA_TERRAIN_UPLOAD_POST_WORLD && frame->terrain_upload_phase != LUCIORA_TERRAIN_UPLOAD_PRE_WORLD) ||
        (_stats.accepted_frames && (frame->frame_index <= _stats.frame_index || frame->world_epoch < _stats.world_epoch))) {
        return Reject("invalid frame order");
    }
    const auto* terrain = frame->terrain;
    if (!terrain || reinterpret_cast<uintptr_t>(terrain) % alignof(luciora_terrain_scene_desc) || terrain->struct_size != sizeof(*terrain) ||
        terrain->visible_section_count > kMaxSectionId || terrain->upserted_section_count > kMaxSectionId ||
        terrain->removed_section_count > kMaxSectionId ||
        !Array(terrain->visible_section_ids, terrain->visible_section_count, terrain->visible_section_bytes) ||
        !Array(terrain->upserted_sections, terrain->upserted_section_count, terrain->upserted_section_bytes) ||
        !Array(terrain->removed_section_ids, terrain->removed_section_count, terrain->removed_section_bytes)) return Reject("invalid terrain array");
    if (!resources.IsTexture(terrain->block_atlas) || !resources.IsTexture(terrain->lightmap)) return Reject("unknown atlas or lightmap");
    if (!terrain->atlas_width || !terrain->atlas_height || !terrain->atlas_mip_levels || terrain->reserved) {
        return Reject("invalid atlas geometry or reserved field");
    }
    const auto flags = terrain->capability_flags;
    const bool lut = terrain->material_lut_atlas != 0;
    if (flags & ~0xfffu || terrain->takeover_level < LUCIORA_TAKEOVER_L1_PER_DRAW || terrain->takeover_level > LUCIORA_TAKEOVER_L3_EXCLUSIVE_RESIDENT ||
        bool(flags & LUCIORA_CAP_RESIDENT_360_SCENE) != (terrain->takeover_level == LUCIORA_TAKEOVER_L3_EXCLUSIVE_RESIDENT) ||
        bool(flags & LUCIORA_CAP_COMPANION_NORMAL) != bool(terrain->normal_atlas) ||
        bool(flags & LUCIORA_CAP_COMPANION_SPECULAR) != bool(terrain->specular_atlas) ||
        bool(flags & LUCIORA_CAP_ATLAS_MATERIAL_LUT) != lut || lut != bool(terrain->material_lut_width) || lut != bool(terrain->material_lut_height) ||
        (lut && (!resources.IsTexture(terrain->material_lut_atlas) || terrain->atlas_width % terrain->material_lut_width ||
                 terrain->atlas_height % terrain->material_lut_height || terrain->atlas_width / terrain->material_lut_width != terrain->atlas_height / terrain->material_lut_height)))
        return Reject("invalid terrain capabilities or material atlas");
    if (terrain->normal_atlas && !resources.IsTexture(terrain->normal_atlas)) return Reject("unknown normal atlas");
    if (terrain->specular_atlas && !resources.IsTexture(terrain->specular_atlas)) return Reject("unknown specular atlas");

    ++_visit;
    luciora_scene_stats next{};
    next.frame_index = frame->frame_index;
    next.world_epoch = frame->world_epoch;
    next.accepted_frames = _stats.accepted_frames + 1;
    next.section_count = terrain->visible_section_count;
    if (terrain->normal_atlas) next.pbr_atlas_flags |= LUCIORA_FACE_HAS_PBR_NORMAL;
    if (terrain->specular_atlas) next.pbr_atlas_flags |= LUCIORA_FACE_HAS_PBR_SPECULAR;
    next.semantic_draws = frame->semantic_draw_count;
    next.opaque_draws = frame->opaque_draw_count;
    uint64_t rigid = 0;
    uint64_t particles = 0;
    uint32_t semantic = 0;
    uint32_t opaque = 0;
    const uint64_t total = uint64_t{next.semantic_draws} + next.opaque_draws;
    if (total > UINT32_MAX) return Reject("draw count overflow");
    for (uint32_t i = 0; i < total; ++i) {
        if (semantic < next.semantic_draws && frame->semantic_draws[semantic].sequence == i) {
            const auto& draw = frame->semantic_draws[semantic++];
            if (draw.geometry_kind != LUCIORA_GEOMETRY_VERTEX_SLICE) {
                auto& cursor = draw.geometry_kind == LUCIORA_GEOMETRY_RIGID_INSTANCES ? rigid : particles;
                if (cursor != draw.first_instance) return Reject("overlap or gap in instance stream");
                cursor += draw.instance_count;
            }
            if (!ValidateSemantic(resources, draw, *frame, strict, next)) return Reject("invalid semantic draw");
        } else if (opaque < next.opaque_draws && frame->opaque_draws[opaque].sequence == i) {
            if (!ValidateOpaque(resources, frame->opaque_draws[opaque++], *frame, strict, next)) return Reject("invalid opaque draw");
        } else {
            return Reject("invalid draw sequence");
        }
    }
    if (rigid * sizeof(luciora_rigid_instance_desc) != frame->rigid_instance_bytes ||
        particles * sizeof(luciora_particle_instance_desc) != frame->particle_instance_bytes) return Reject("unused instances");
    // Complete all independent draw checks before touching residency. Visit stamps are scratch
    // state, unique even for failed submissions. Epoch replacement is a reversible swap.
    const bool reset = _stats.accepted_frames && frame->world_epoch > _stats.world_epoch;
    std::vector<ResidentSection> previous;
    if (reset) previous.swap(_sections);
    next.resident_sections = reset ? 0 : _stats.resident_sections;
    const auto originalSize = _sections.size();
    const char* failure = "invalid terrain delta, visibility or slice";
    bool accepted = false;
    try {
        accepted = ApplyTerrain(*terrain, frame->view, strict, next);
    } catch (...) {
        failure = "allocation failed";
    }
    if (!accepted) {
        for (auto i = _undo.rbegin(); i != _undo.rend(); ++i) _sections[i->Id] = i->Previous;
        _undo.clear();
        while (_sections.size() > originalSize) _sections.pop_back();
        if (reset) previous.swap(_sections);
        return Reject(failure);
    }
    _undo.clear();
    _stats = next;
    return LUCIORA_STATUS_OK;
}

luciora_status SceneSink::Query(luciora_scene_stats* stats) const noexcept {
    if (!stats || stats->struct_size != sizeof(*stats)) {
        std::fprintf(stderr, "[Luciora] Invalid stats output\n");
        return LUCIORA_STATUS_FAILED;
    }
    *stats = _stats;
    stats->validation_errors = _errors;
    stats->material_count = static_cast<uint32_t>(_materials.size());
    stats->struct_size = sizeof(*stats);
    return LUCIORA_STATUS_OK;
}
}  // namespace luciora
