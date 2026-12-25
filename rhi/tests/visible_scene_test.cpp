#include "visible_scene_test.h"
#include <luciora/geometry/quad_indices.h>
#include <luciora/world/visible_scene.h>

#include <algorithm>
#include <array>
#include <cstdio>

#define CHECK(expr)                                                          \
    do {                                                                     \
        if (!(expr)) {                                                       \
            std::fprintf(stderr, "%s failed on line %d\n", #expr, __LINE__); \
            return 1;                                                        \
        }                                                                    \
    } while (0)

int luciora::TestVisibleScene() {
    std::array<uint32_t, 12> indices{};
    const auto bytes = std::as_writable_bytes(std::span{indices});
    CHECK(!WriteQuadIndices(bytes.first(bytes.size() - 1), 2));
    CHECK(!WriteQuadIndices(bytes, 1));
    CHECK(WriteQuadIndices(bytes, 2));
    constexpr uint32_t kExpected[]{0, 1, 2, 2, 3, 0, 4, 5, 6, 6, 7, 4};
    CHECK(std::ranges::equal(indices, kExpected));

    constexpr uint32_t kLargeQuadCount = 16385;
    static std::array<uint32_t, kLargeQuadCount * 6> large{};
    CHECK(WriteQuadIndices(std::as_writable_bytes(std::span{large}), kLargeQuadCount));
    CHECK(large.back() == 65536 && large[large.size() - 2] == 65539);

    CHECK(VisibleScene::Visibility(500, 400, 300) == 0.f);
    CHECK(VisibleScene::Visibility(500, 650, 300) == .5f);
    CHECK(VisibleScene::Visibility(500, 800, 300) == 1.f);
    CHECK(VisibleScene::Visibility(500, 500, 0) == 1.f);
    VisibleScene scene;
    luciora_world_view_desc view{};
    view.struct_size = sizeof(view);
    for (int i = 0; i < 16; i += 5) view.projection[i] = view.view_rotation[i] = view.inv_view_rotation[i] = 1;
    luciora_terrain_section_desc section{};
    section.struct_size = sizeof(section);
    section.section_id = 1;
    section.layer_count = 1;
    auto& layer = section.layers[0];
    layer.struct_size = sizeof(layer);
    layer.heap_resource_id = 7;
    layer.face_count = 10;
    layer.byte_size = 448;
    layer.index_count = 60;
    layer.buckets[0] = {0, 2};
    layer.buckets[1] = {2, 3};
    layer.buckets[6] = {5, 5};
    uint32_t id[] = {1};
    view.camera_block[0] = 1;
    CHECK(scene.Apply(1, view, {}, {&section, 1}, id));
    TerrainArgument args[LUCIORA_BUCKET_COUNT]{};
    CHECK(VisibleScene::Emit(scene.Layers()[0], 3, args) == 2);
    CHECK(args[0].Count == 12 && args[1].Count == 30 && args[1].First == 30 && !args[1].BaseVertex);
    CHECK(Frustum::From(view).Intersects(section, view));
    view.camera_block[0] = 4;
    CHECK(!Frustum::From(view).Intersects(section, view));
    FrustumBlock blocks[2]{};
    uint32_t outside[21]{};
    for (int i = 0; i < 21; ++i) {
        auto& block = blocks[i / FrustumBlock::kWidth];
        for (int a = 0; a < 3; ++a) {
            const float origin = float((i * (a + 1)) % 7 - 3);
            block.Min[a][i % FrustumBlock::kWidth] = origin - 1;
            block.Max[a][i % FrustumBlock::kWidth] = origin + 1;
        }
    }
    const auto frustum = Frustum::From(view);
    frustum.Cull(blocks, outside);
    for (int i = 0; i < 21; ++i) {
        auto box = section;
        for (int a = 0; a < 3; ++a) {
            box.origin[a] = view.camera_block[a] + (i * (a + 1)) % 7 - 3;
            box.min_xyz[a] = -1;
            box.max_xyz[a] = 1;
        }
        CHECK(bool(outside[i]) != frustum.Intersects(box, view));
    }
    auto side = section;
    side.origin[0] = view.camera_block[0] - 1;
    auto rotated = DepthView(view, 1);
    CHECK(rotated.view_rotation[2] == 1 && rotated.view_rotation[8] == -1);
    CHECK(rotated.inv_view_rotation[2] == -1 && rotated.inv_view_rotation[8] == 1);
    CHECK(Frustum::From(view).Intersects(side, view));
    CHECK(!Frustum::From(rotated).Intersects(side, rotated));
    CHECK(Frustum::From(DepthView(view, 3)).Intersects(side, view));
    CHECK(DepthView(view, 4).view_rotation[0] == 1);
    view.camera_block[0] = -4;
    CHECK(scene.Apply(1, view, {}, {}, id));
    CHECK(VisibleScene::Emit(scene.Layers()[0], 0, args) == 1 && args[0].First == 12 && args[0].Count == 48);
    layer.layer = LUCIORA_CUTOUT;
    CHECK(scene.Apply(1, view, {}, {&section, 1}, id));
    CHECK(VisibleScene::Emit(scene.Layers()[0], 0, args) == 1 && args[0].Count == 48);
    TerrainHeader header{};
    CHECK(VisibleScene::Subdraw(scene.Layers()[0], 0, header));
    CHECK(!VisibleScene::Subdraw(scene.Layers()[0], 1, header));
    CHECK(!scene.Apply(1, view, id, {}, id));
    CHECK(!scene.Apply(2, view, {}, {}, id));

    // Swapping the main view changes neither residency nor the submitted section order.
    auto other = section;
    other.section_id = 2;
    other.layers[0].heap_resource_id = 8;
    const luciora_terrain_section_desc residents[]{section, other};
    CHECK(scene.Apply(3, view, {}, residents, id));
    CHECK(scene.Layers().size() == 1 && scene.Layers()[0].Layer->heap_resource_id == 7);
    uint32_t turned[]{2, 1};
    CHECK(scene.Apply(3, view, {}, {}, turned));
    CHECK(scene.Layers().size() == 2 && scene.Layers()[0].Section->section_id == 2 && scene.Layers()[1].Section->section_id == 1);
    CHECK(scene.Apply(3, view, {}, {}, {}));
    CHECK(scene.Layers().empty());
    CHECK(scene.Apply(3, view, {}, {}, id));
    CHECK(scene.Layers().size() == 1 && scene.Layers()[0].Section->section_id == 1);
    layer.layer = LUCIORA_TRANSLUCENT;
    layer.index_resource_id = 11;
    for (const auto stride : {2u, 4u}) {
        layer.index_byte_size = layer.index_count * stride;
        layer.index_byte_offset = 37 * stride;
        CHECK(scene.Apply(3, view, {}, {&section, 1}, id));
        CHECK(VisibleScene::Emit(scene.Layers()[0], 7, args) == 1);
        CHECK(args[0].Count == 60 && args[0].First == 37 && args[0].FirstInstance == 7);
        layer.index_byte_offset++;
        CHECK(scene.Apply(3, view, {}, {&section, 1}, id));
        CHECK(!VisibleScene::Emit(scene.Layers()[0], 7, args));
    }
    layer.buckets[0] = {2, 2};
    CHECK(!scene.Apply(2, view, {}, {&section, 1}, id));
    return 0;
}

int main() { return luciora::TestVisibleScene(); }
