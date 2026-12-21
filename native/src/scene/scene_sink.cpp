#include <luciora/scene/scene_sink.h>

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

bool ValidView(const luciora_world_view_desc& view) noexcept {
    for (float fraction : view.camera_fraction) {
        if (!(fraction >= 0 && fraction < 1)) return false;
    }
    return view.struct_size == sizeof(view) && view.use_improved_transparency <= 1 &&
           std::isfinite(view.partial_tick) && Finite(view.projection) && Finite(view.view_rotation) &&
           Finite(view.inv_view_rotation) && Finite(view.fog_color) && Finite(view.fog_distances);
}

// Camera inside a slab sees both directions. Keep boundary cases and non-axis faces.
uint32_t VisibleMask(const luciora_world_view_desc& view, const luciora_terrain_section_desc& section) noexcept {
    uint32_t mask = 1u << 6;
    for (unsigned axis = 0; axis < 3; ++axis) {
        double camera = static_cast<double>(view.camera_block[axis]) - section.origin[axis] + view.camera_fraction[axis];
        if (camera >= section.min_xyz[axis]) mask |= 1u << (axis * 2);
        if (camera <= section.max_xyz[axis]) mask |= 2u << (axis * 2);
    }
    return mask;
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
    return (!count || (ptr && reinterpret_cast<uintptr_t>(ptr) % alignof(T) == 0)) && bytes == count * sizeof(T);
}

}  // namespace

luciora_status SceneSink::Reject(const char* reason) noexcept {
    ++_stats.validation_errors;
    std::fprintf(stderr, "[Luciora] Scene validation failed: %s\n", reason);
    return LUCIORA_STATUS_FAILED;
}

luciora_status SceneSink::Register(luciora_resource_id id, luciora_resource_kind kind, uint64_t capacity) {
    if (id <= _lastId || (kind != LUCIORA_RESOURCE_BUFFER && kind != LUCIORA_RESOURCE_TEXTURE) ||
        (kind == LUCIORA_RESOURCE_TEXTURE && capacity != 0)) {
        return Reject("invalid resource registration or recycled ID");
    }
    _resources.emplace(id, Resource{kind, capacity, 0});
    _lastId = id;
    return LUCIORA_STATUS_OK;
}

luciora_status SceneSink::Unregister(luciora_resource_id id) noexcept {
    return _resources.erase(id) == 1 ? LUCIORA_STATUS_OK : Reject("unknown resource ID");
}

bool SceneSink::IsTexture(luciora_resource_id id) const noexcept {
    auto it = _resources.find(id);
    return it != _resources.end() && it->second.Kind == LUCIORA_RESOURCE_TEXTURE;
}

bool SceneSink::VisitSlice(luciora_resource_id id, uint64_t offset, uint64_t size, luciora_scene_stats& next) noexcept {
    auto it = _resources.find(id);
    if (it == _resources.end() || it->second.Kind != LUCIORA_RESOURCE_BUFFER) return false;
    auto& resource = it->second;
    if (size == 0 || offset > resource.Capacity || size > resource.Capacity - offset) return false;
    if (resource.LastVisit != _visit) {
        resource.LastVisit = _visit;
        ++next.heap_count;
    }
    return true;
}

bool SceneSink::ValidateLayer(const luciora_terrain_layer_desc& layer, uint32_t mask, luciora_scene_stats& next) noexcept {
    const uint64_t faces = layer.face_count;
    const uint64_t headers = faces * 32;
    if (!faces || faces * 6 != layer.index_count || layer.byte_offset % 16 != 0 ||
        layer.byte_size <= headers || (layer.byte_size - headers) % 128 != 0 ||
        (layer.byte_size - headers) / 128 > faces ||
        !VisitSlice(layer.heap_resource_id, layer.byte_offset, layer.byte_size, next) ||
        layer.face_texel_offset != layer.byte_offset / 16 ||
        layer.baked_texel_offset != (layer.byte_offset + headers) / 16) return false;

    if (layer.layer == LUCIORA_TRANSLUCENT) {
        const uint64_t indices = layer.index_count;
        if ((layer.index_byte_size != indices * 2 && layer.index_byte_size != indices * 4) ||
            layer.index_byte_offset % (layer.index_byte_size / indices) != 0 ||
            !VisitSlice(layer.index_resource_id, layer.index_byte_offset, layer.index_byte_size, next)) return false;
        ++next.translucent_sections;
    } else if (layer.index_resource_id || layer.index_byte_offset || layer.index_byte_size) {
        return false;
    }

    uint64_t cursor = 0;
    for (unsigned i = 0; i < LUCIORA_BUCKET_COUNT; ++i) {
        const auto& bucket = layer.buckets[i];
        if (bucket.start_quad != cursor || (layer.layer != LUCIORA_SOLID && i != 6 && bucket.quad_count)) return false;
        cursor += bucket.quad_count;
        if (!(mask & (1u << i))) next.culled_faces += bucket.quad_count;
    }
    if (cursor != faces) return false;
    next.face_count += faces;
    if (layer.layer == LUCIORA_SOLID) {
        next.solid_faces += faces;
        next.visible_bucket_mask |= mask;
    }
    return true;
}

bool SceneSink::IsSlice(const luciora_buffer_slice& slice) const noexcept {
    auto it = _resources.find(slice.resource_id);
    return it != _resources.end() && it->second.Kind == LUCIORA_RESOURCE_BUFFER && slice.byte_size &&
           slice.byte_offset <= it->second.Capacity && slice.byte_size <= it->second.Capacity - slice.byte_offset;
}

bool SceneSink::ValidateSemantic(const luciora_semantic_draw_desc& draw, const luciora_scene_frame_desc& frame, luciora_scene_stats& next) const noexcept {
    if (draw.struct_size != sizeof(draw) || (draw.domain != LUCIORA_WORLD_LIT && draw.domain != LUCIORA_VIEW_MODEL) ||
        draw.temporal_policy > LUCIORA_POST_TEMPORAL || (draw.domain == LUCIORA_WORLD_LIT && draw.temporal_policy == LUCIORA_POST_TEMPORAL) ||
        (draw.domain == LUCIORA_VIEW_MODEL && (!frame.has_view_model || draw.temporal_policy == LUCIORA_STABLE)) ||
        draw.vertex_layout > LUCIORA_VERTEX_ENTITY_GLINT_SPECIAL || draw.alpha_mode > LUCIORA_ALPHA_TRANSLUCENT ||
        !(draw.alpha_cutoff >= 0 && draw.alpha_cutoff <= 1) || !(draw.glint_alpha >= 0 && draw.glint_alpha <= 1) ||
        draw.flags & ~15u || draw.material_id || !Finite(draw.world_rel_matrix) || !Finite(draw.color_modulator) ||
        !Finite(draw.glint_texture_matrix)) return false;

    const bool glint = (draw.flags & LUCIORA_SEMANTIC_INLINE_GLINT) != 0;
    const bool dissolve = (draw.flags & LUCIORA_SEMANTIC_DISSOLVING) != 0;
    if ((glint && (dissolve || draw.temporal_policy != LUCIORA_REACTIVE)) ||
        (glint || dissolve) != (draw.aux_texture != 0) || !IsTexture(draw.albedo_texture) ||
        (draw.overlay_texture && !IsTexture(draw.overlay_texture)) || (draw.lightmap_texture && !IsTexture(draw.lightmap_texture)) ||
        (draw.aux_texture && !IsTexture(draw.aux_texture))) return false;
    // ENTITY, NEW_ENTITY, BLOCK, PARTICLE, POSITION_COLOR_TEX_LIGHT, ENTITY_GLINT_SPECIAL.
    constexpr uint32_t kStrides[] = {36, 36, 28, 28, 28, 44};
    if (!IsSlice(draw.vertex_slice) || !draw.vertex_count || draw.vertex_stride != kStrides[draw.vertex_layout] || !draw.index_count ||
        uint64_t{draw.vertex_count} * draw.vertex_stride > draw.vertex_slice.byte_size ||
        (draw.base_vertex >= 0 && static_cast<uint32_t>(draw.base_vertex) >= draw.vertex_count)) return false;
    if (Empty(draw.index_slice)) {
        if (draw.index_stride || draw.first_index % 6 || draw.index_count % 6 || draw.base_vertex < 0 ||
            (uint64_t{draw.first_index} + draw.index_count) / 6 * 4 + draw.base_vertex > draw.vertex_count) return false;
    } else if (!IsSlice(draw.index_slice) || !IndexRange(draw.index_slice, draw.index_stride, draw.first_index, draw.index_count)) {
        return false;
    }
    if (glint) ++next.inline_glint_draws;
    ++next.domain_draws[draw.domain];
    return true;
}

bool SceneSink::ValidateOpaque(const luciora_opaque_draw_desc& draw, const luciora_scene_frame_desc& frame, luciora_scene_stats& next) const noexcept {
    if (draw.struct_size != sizeof(draw) || draw.reserved || !draw.pipeline_id ||
        (draw.domain != LUCIORA_WORLD_VFX && draw.domain != LUCIORA_WORLD_UI && draw.domain != LUCIORA_VIEW_MODEL) ||
        (draw.domain == LUCIORA_VIEW_MODEL && !frame.has_view_model) ||
        (draw.temporal_policy != LUCIORA_REACTIVE && draw.temporal_policy != LUCIORA_POST_TEMPORAL) ||
        (draw.domain == LUCIORA_WORLD_VFX && draw.temporal_policy != LUCIORA_REACTIVE) ||
        draw.depth_test > 1 || draw.depth_write > 1 || draw.has_depth_bias > 1 || draw.depth_compare > 7 ||
        draw.blend_mode > LUCIORA_BLEND_OTHER || draw.flags & ~7u || !Rect(draw.viewport) ||
        ((draw.flags & LUCIORA_SCISSOR) && !Rect(draw.scissor)) || draw.oit_stage > 3 ||
        (draw.oit_stage && !frame.view.use_improved_transparency) ||
        !Array(draw.bindings, draw.binding_count, draw.binding_bytes) ||
        (draw.push_constant_bytes && !draw.push_constants)) return false;
    for (const auto& slice : draw.vertex_slices) {
        if (!Empty(slice) && !IsSlice(slice)) return false;
    }
    const bool indexed = (draw.flags & LUCIORA_INDEXED) != 0;
    const bool indirect = (draw.flags & LUCIORA_INDIRECT) != 0;
    if (!draw.draw_count) return false;
    if (indirect) {
        if (!IsSlice(draw.indirect_slice) || draw.indirect_slice.byte_offset % 4 ||
            draw.indirect_slice.byte_size < uint64_t{draw.draw_count} * (indexed ? 20 : 16)) return false;
    } else if (!Empty(draw.indirect_slice) || draw.draw_count != 1 || !draw.element_count || !draw.instance_count) {
        return false;
    }
    if (indexed) {
        if (!IsSlice(draw.index_slice) || !IndexRange(draw.index_slice, draw.index_stride, draw.first_element, draw.element_count)) return false;
    } else if (draw.index_stride || !Empty(draw.index_slice)) {
        return false;
    }
    uint32_t mask = 0;
    bool input = false;
    for (uint32_t i = 0; i < draw.binding_count; ++i) {
        const auto& binding = draw.bindings[i];
        const auto& slice = binding.resource;
        if (binding.struct_size != sizeof(binding) || binding.kind > LUCIORA_SUBPASS_INPUT ||
            (i && binding.slot <= draw.bindings[i - 1].slot)) return false;
        if (binding.kind == LUCIORA_UNIFORM_BUFFER || binding.kind == LUCIORA_TEXEL_BUFFER) {
            if (!IsSlice(slice) || binding.sampler_id) return false;
            const auto& projection = frame.world_projection;
            if (binding.kind == LUCIORA_UNIFORM_BUFFER && slice.resource_id == projection.resource_id &&
                slice.byte_offset == projection.byte_offset && slice.byte_size == projection.byte_size) {
                if (binding.slot >= 32) return false;
                mask |= 1u << binding.slot;
            }
        } else {
            if (!IsTexture(slice.resource_id) || slice.byte_offset || slice.byte_size ||
                (binding.kind == LUCIORA_SAMPLED_TEXTURE) != (binding.sampler_id != 0)) return false;
            input |= binding.kind == LUCIORA_SUBPASS_INPUT;
        }
    }
    if (draw.world_projection_slot_mask != mask || (draw.oit_stage > 1 && !input)) return false;
    next.world_projection_matches += std::popcount(mask);
    if (draw.oit_stage) ++next.oit_draws;
    ++next.domain_draws[draw.domain];
    return true;
}

luciora_status SceneSink::Submit(const luciora_scene_frame_desc* frame) noexcept {
    if (!frame || frame->struct_size != sizeof(*frame) ||
        frame->has_view_model > 1 || !Finite(frame->view_model_projection) ||
        !Array(frame->semantic_draws, frame->semantic_draw_count, frame->semantic_bytes) ||
        !Array(frame->opaque_draws, frame->opaque_draw_count, frame->opaque_bytes) ||
        (Empty(frame->world_projection) ? frame->semantic_draw_count || frame->opaque_draw_count
                                        : !IsSlice(frame->world_projection) || frame->world_projection.byte_size < 64)) return Reject("invalid frame");
    if (!ValidView(frame->view)) {
        const auto& v = frame->view;
        std::fprintf(stderr, "[Luciora] View size=%u projection=%d rotation=%d inverse=%d camera=%g,%g,%g fog=%d distances=%g,%g,%g,%g tick=%g improved=%u\n",
                     v.struct_size, Finite(v.projection), Finite(v.view_rotation), Finite(v.inv_view_rotation),
                     v.camera_fraction[0], v.camera_fraction[1], v.camera_fraction[2], Finite(v.fog_color),
                     v.fog_distances[0], v.fog_distances[1], v.fog_distances[2], v.fog_distances[3], v.partial_tick, v.use_improved_transparency);
        return Reject("invalid view");
    }
    if (frame->pre_world_uploads != 1 || frame->world_extracted != 1 || frame->post_world_terrain_upload_after_world != 1 ||
        (_stats.accepted_frames && (frame->frame_index <= _stats.frame_index || frame->world_epoch < _stats.world_epoch))) {
        return Reject("invalid frame order");
    }
    const auto* terrain = frame->terrain;
    if (!terrain || terrain->struct_size != sizeof(*terrain) ||
        terrain->section_bytes != terrain->section_count * sizeof(luciora_terrain_section_desc) ||
        (terrain->section_count && !terrain->sections)) return Reject("invalid terrain array");
    if (!IsTexture(terrain->block_atlas) || !IsTexture(terrain->lightmap)) return Reject("unknown atlas or lightmap");

    ++_visit;
    luciora_scene_stats next{};
    next.frame_index = frame->frame_index;
    next.world_epoch = frame->world_epoch;
    next.accepted_frames = _stats.accepted_frames + 1;
    next.validation_errors = _stats.validation_errors;
    next.section_count = terrain->section_count;
    for (uint32_t i = 0; i < terrain->section_count; ++i) {
        const auto& section = terrain->sections[i];
        if (section.struct_size != sizeof(section) || section.reserved || !section.layer_count ||
            section.layer_count > LUCIORA_LAYER_COUNT || !Finite(section.min_xyz) || !Finite(section.max_xyz)) return Reject("invalid section");
        bool compact = false;
        for (unsigned axis = 0; axis < 3; ++axis) {
            if (section.min_xyz[axis] > section.max_xyz[axis]) return Reject("inverted bounds");
            compact |= section.max_xyz[axis] - section.min_xyz[axis] < 16;
        }
        if (compact) ++next.compact_sections;
        const uint32_t mask = VisibleMask(frame->view, section);
        uint32_t used = 0;
        for (uint32_t j = 0; j < section.layer_count; ++j) {
            const auto& layer = section.layers[j];
            if (layer.struct_size != sizeof(layer) || layer.layer >= LUCIORA_LAYER_COUNT ||
                (used & (1u << layer.layer))) return Reject("invalid or duplicate layer");
            used |= 1u << layer.layer;
            if (!ValidateLayer(layer, mask, next)) return Reject("invalid heap slice, resource or quad ranges");
        }
    }
    next.semantic_draws = frame->semantic_draw_count;
    next.opaque_draws = frame->opaque_draw_count;
    uint32_t semantic = 0;
    uint32_t opaque = 0;
    const uint64_t total = uint64_t{next.semantic_draws} + next.opaque_draws;
    if (total > UINT32_MAX) return Reject("draw count overflow");
    for (uint32_t i = 0; i < total; ++i) {
        if (semantic < next.semantic_draws && frame->semantic_draws[semantic].sequence == i) {
            if (!ValidateSemantic(frame->semantic_draws[semantic++], *frame, next)) return Reject("invalid semantic draw");
        } else if (opaque < next.opaque_draws && frame->opaque_draws[opaque].sequence == i) {
            if (!ValidateOpaque(frame->opaque_draws[opaque++], *frame, next)) return Reject("invalid opaque draw");
        } else {
            return Reject("invalid draw sequence");
        }
    }
    _stats = next;
    return LUCIORA_STATUS_OK;
}

luciora_status SceneSink::Query(luciora_scene_stats* stats) const noexcept {
    if (!stats || stats->struct_size != sizeof(*stats)) {
        std::fprintf(stderr, "[Luciora] Invalid stats output\n");
        return LUCIORA_STATUS_FAILED;
    }
    *stats = _stats;
    stats->struct_size = sizeof(*stats);
    return LUCIORA_STATUS_OK;
}
}  // namespace luciora
