#include "visible_scene_test.h"
#include "core/quad_indices.h"
#include "core/terrain_packer.h"
#include "core/visible_scene.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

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

    // Verify LUCIORA_TERRAIN_VANILLA_SLIM acceptance in VisibleScene and TerrainPacker precision.
    {
        auto slimSection = section;
        slimSection.section_id = 5;
        auto& slimLayer = slimSection.layers[0];
        slimLayer.layer = LUCIORA_SOLID;
        slimLayer.format = LUCIORA_TERRAIN_VANILLA_SLIM;
        slimLayer.face_count = 2;
        slimLayer.index_count = 12;
        slimLayer.index_resource_id = 0;
        slimLayer.index_byte_offset = 0;
        slimLayer.index_byte_size = 0;
        slimLayer.byte_offset = 160;
        slimLayer.byte_size = 160;
        slimLayer.face_texel_offset = 10;
        slimLayer.baked_texel_offset = 0;
        for (auto& b : slimLayer.buckets) b = {0, 0};
        slimLayer.buckets[2] = {0, 1};
        slimLayer.buckets[6] = {1, 1};
        uint32_t slimId[] = {5};
        CHECK(scene.Apply(4, view, {}, {&slimSection, 1}, slimId));
        CHECK(scene.Layers().size() == 1 && scene.Layers()[0].Layer->format == LUCIORA_TERRAIN_VANILLA_SLIM);
    }

    // Build a 2-face vanilla buffer (face 0 = sloped OTHER, face 1 = +Y axial quad) to test
    // single-pass bucketing, translucent order preservation, 1/16 grid exactness, and 8192^2 UV accuracy.
    {
        std::vector<uint8_t> src(2u * 32u + 2u * 128u, 0u);
        auto putU32 = [&](size_t offset, uint32_t v) { std::memcpy(src.data() + offset, &v, 4u); };
        auto putF32 = [&](size_t offset, float v) { std::memcpy(src.data() + offset, &v, 4u); };
        auto packGrid = [](int block) -> uint32_t { return static_cast<uint32_t>((block * 15 + 7) & 255); };

        // Face 0: grid (1, 2, 3), color (a=255, r=200, g=100, b=50), brightness=255 all, baked=0 (sloped -> OTHER)
        putU32(0, packGrid(1) | (packGrid(2) << 8u) | (packGrid(3) << 16u));
        putU32(4, 255u | (200u << 8u) | (100u << 16u) | (50u << 24u));
        putU32(8, 0xFFFFFFFFu);
        putU32(12, 0x00F000E0u);
        putU32(16, 0x00D000C0u);
        putU32(20, 0u);

        // Face 1: grid (0, 1, 0), color (a=255, r=255, g=128, b=64), brightness=128 all, baked=1 (+Y axial -> bucket 2)
        putU32(32, packGrid(0) | (packGrid(1) << 8u) | (packGrid(0) << 16u));
        putU32(36, 255u | (255u << 8u) | (128u << 16u) | (64u << 24u));
        putU32(40, 0x80808080u);
        putU32(44, 0x12345678u);
        putU32(48, 0x9ABCDEF0u);
        putU32(52, 1u);

        // Baked quad 0 (sloped): 8192^2 atlas sub-texel UV check
        constexpr float kAtlas = 8192.0f;
        const float u0 = 1234.0f / kAtlas;
        const float v0 = 4097.0f / kAtlas;
        const float u1 = 1250.0f / kAtlas;
        const float v1 = 4113.0f / kAtlas;
        const std::array<std::array<float, 5>, 4> sloped{{
            {0.0f, 0.0f, 0.0f, u0, v0},
            {1.0f, 0.5f, 0.0f, u1, v0},
            {1.0f, 1.0f, 1.0f, u1, v1},
            {0.0f, 0.5f, 1.0f, u0, v1},
        }};
        for (uint32_t c = 0u; c < 4u; ++c) {
            const size_t base = 64u + c * 32u;
            for (uint32_t k = 0u; k < 5u; ++k) putF32(base + k * 4u, sloped[c][k]);
            putU32(base + 20u, 0x80FFFFFFu);
        }

        // Baked quad 1 (+Y axial at y=1.0, exact 1/16 grid coordinates)
        const std::array<std::array<float, 5>, 4> topQuad{{
            {0.0625f, 1.0f, 0.0625f, u0, v0},
            {0.0625f, 1.0f, 0.9375f, u0, v1},
            {0.9375f, 1.0f, 0.9375f, u1, v1},
            {0.9375f, 1.0f, 0.0625f, u1, v0},
        }};
        for (uint32_t c = 0u; c < 4u; ++c) {
            const size_t base = 64u + 128u + c * 32u;
            for (uint32_t k = 0u; k < 5u; ++k) putF32(base + k * 4u, topQuad[c][k]);
            putU32(base + 20u, 0xFFFFFFFFu);
        }

        // Confirm UNORM16 (64B candidate) introduces > 0.05 texel error at 8192^2 (v0=4097/8192 -> 0.0625 texels)
        // while 80B IEEE float32 has 0.0 error.
        const uint16_t vUnorm16 = static_cast<uint16_t>(std::lround(v0 * 65535.0f));
        const float vUnorm16ErrTexels = std::abs((float(vUnorm16) / 65535.0f) - v0) * kAtlas;
        CHECK(vUnorm16ErrTexels > 0.05f);

        uint64_t slimBytes = 0u;
        CHECK(MeasureTerrainLayer(LUCIORA_GPU_TERRAIN_LAYOUT_VANILLA_SLIM, LUCIORA_SOLID, src.size(), 2u, slimBytes));
        CHECK(slimBytes == 160u);
        std::vector<uint8_t> dst(slimBytes, 0u);
        luciora_gpu_pack_terrain_result res{};
        CHECK(PackTerrainLayer(LUCIORA_GPU_TERRAIN_LAYOUT_VANILLA_SLIM, LUCIORA_SOLID, LUCIORA_GPU_PACK_NONE,
                               src.data(), src.size(), 2u, dst.data(), dst.size(), res));
        CHECK(res.format == LUCIORA_TERRAIN_VANILLA_SLIM && res.packed_bytes == 160u);
        // Bucket 2 (+Y) holds face 1 at slot 0; bucket 6 (OTHER) holds face 0 at slot 1.
        CHECK(res.buckets[2].start_quad == 0u && res.buckets[2].quad_count == 1u);
        CHECK(res.buckets[6].start_quad == 1u && res.buckets[6].quad_count == 1u);

        auto getU32 = [&](const std::vector<uint8_t>& buf, size_t off) {
            uint32_t v = 0u;
            std::memcpy(&v, buf.data() + off, 4u);
            return v;
        };
        auto getF32 = [&](const std::vector<uint8_t>& buf, size_t off) {
            float v = 0.0f;
            std::memcpy(&v, buf.data() + off, 4u);
            return v;
        };

        // Slot 0 (topQuad at grid y=1 + local y=1.0 = 2.0, x=0.0625, z=0.0625): bit-exact 1/16 grid recovery!
        const uint32_t w0x = getU32(dst, 0u);
        const uint32_t w0y = getU32(dst, 4u);
        CHECK(float(w0x & 65535u) * kVanillaSlimInvPosScale + kVanillaSlimOriginBias == 0.0625f);
        CHECK(float(w0x >> 16u) * kVanillaSlimInvPosScale + kVanillaSlimOriginBias == 2.0f);
        CHECK(float(w0y & 65535u) * kVanillaSlimInvPosScale + kVanillaSlimOriginBias == 0.0625f);
        CHECK((w0y >> 16u) == 0x5678u);
        // Bit-exact IEEE float32 UV recovery at 8192^2!
        CHECK(getF32(dst, 8u) == u0 && getF32(dst, 12u) == v0);

        // Premultiplied color on slot 0 (255,128,64 * 128/255 -> 128,64,32,255)
        const uint32_t c0 = getU32(dst, 64u);
        CHECK((c0 & 255u) == 128u && ((c0 >> 8u) & 255u) == 64u && ((c0 >> 16u) & 255u) == 32u && ((c0 >> 24u) & 255u) == 255u);

        // Translucent packing MUST preserve exact 0..N-1 order (sloped face 0 stays at slot 0!).
        CHECK(PackTerrainLayer(LUCIORA_GPU_TERRAIN_LAYOUT_VANILLA_SLIM, LUCIORA_TRANSLUCENT, LUCIORA_GPU_PACK_EXTENDED_COLOR,
                               src.data(), src.size(), 2u, dst.data(), dst.size(), res));
        CHECK(res.buckets[6].start_quad == 0u && res.buckets[6].quad_count == 2u);
        const uint32_t t0x = getU32(dst, 0u);
        CHECK(float(t0x & 65535u) * kVanillaSlimInvPosScale + kVanillaSlimOriginBias == 1.0f);
        CHECK(float(t0x >> 16u) * kVanillaSlimInvPosScale + kVanillaSlimOriginBias == 2.0f);
        // Extended color multiplies alpha by tint alpha (0x80 -> 128)
        const uint32_t tc0 = getU32(dst, 64u);
        CHECK(((tc0 >> 24u) & 255u) == 128u);
    }
    return 0;
}

int main() {
    try {
        return luciora::TestVisibleScene();
    } catch (...) {
        return 1;
    }
}
