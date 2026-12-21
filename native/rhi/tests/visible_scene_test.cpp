#include "visible_scene_test.h"
#include <luciora/world/visible_scene.h>
#include <cstdio>

#define CHECK(expr)                                                          \
    do {                                                                     \
        if (!(expr)) {                                                       \
            std::fprintf(stderr, "%s failed on line %d\n", #expr, __LINE__); \
            return 1;                                                        \
        }                                                                    \
    } while (0)

int luciora::TestVisibleScene() {
    VisibleScene scene;
    luciora_world_view_desc view{};
    view.struct_size = sizeof(view);
    for (int i = 0; i < 16; i += 5) view.projection[i] = view.view_rotation[i] = 1;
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
        auto& block = blocks[i / FrustumBlock::Width];
        for (int a = 0; a < 3; ++a) {
            const float origin = float((i * (a + 1)) % 7 - 3);
            block.Min[a][i % FrustumBlock::Width] = origin - 1;
            block.Max[a][i % FrustumBlock::Width] = origin + 1;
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
    view.camera_block[0] = -4;
    CHECK(scene.Apply(1, view, {}, {}, id));
    CHECK(VisibleScene::Emit(scene.Layers()[0], 0, args) == 1 && args[0].First == 12 && args[0].Count == 48);
    layer.format = LUCIORA_TERRAIN_SODIUM_COMPACT;
    layer.byte_size = 800;
    layer.byte_offset = 41 * 20;
    layer.tag_slice = {77, 320, 160};
    layer.buckets[0] = {3, 2};
    layer.buckets[1] = {0, 3};
    CHECK(scene.Apply(1, view, id, {&section, 1}, id));
    CHECK(VisibleScene::Emit(scene.Layers()[0], 2, args) == 2);
    CHECK(args[1].BaseVertex == 61 && args[1].FirstInstance == 3 && !args[1].First);
    TerrainHeader header{};
    CHECK(VisibleScene::Subdraw(scene.Layers()[0], 61, header) && header.TagByteOffset == 400);
    CHECK(!VisibleScene::Subdraw(scene.Layers()[0], 62, header));
    // Adjacent visible spans merge even when the facing order is reversed.
    layer.layer = LUCIORA_CUTOUT;
    layer.buckets[1] = {5, 5};
    layer.buckets[6] = {0, 3};
    view.camera_block[0] = 4;
    CHECK(scene.Apply(1, view, {}, {&section, 1}, id));
    CHECK(VisibleScene::Emit(scene.Layers()[0], 5, args) == 1);
    CHECK(args[0].Count == 30 && args[0].BaseVertex == 41 && args[0].FirstInstance == 5);
    layer.layer = LUCIORA_SOLID;
    layer.tag_slice = {};
    layer.flags = LUCIORA_LAYER_CONSTANT_TAG;
    layer.constant_tag[3] = 0x12345678;
    layer.byte_offset = 13 * 20;
    CHECK(scene.Apply(1, view, {}, {&section, 1}, id));
    CHECK(VisibleScene::Subdraw(scene.Layers()[0], 13, header) && header.TagByteOffset == UINT32_MAX &&
          header.Constant[3] == 0x12345678);
    CHECK(!scene.Apply(1, view, id, {}, id));
    CHECK(!scene.Apply(2, view, {}, {}, id));
    layer.buckets[0] = {2, 2};
    CHECK(!scene.Apply(2, view, {}, {&section, 1}, id));
    return 0;
}

int main() { return luciora::TestVisibleScene(); }
