#include "visible_scene_test.h"
#include "core/quad_indices.h"
#include "core/terrain_packer.h"
#include "core/visible_scene.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory_resource>
#include <type_traits>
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
    layer.baked_texel_offset = 20;
    layer.index_count = 60;
    layer.buckets[0] = {0, 2};
    layer.buckets[1] = {2, 3};
    layer.buckets[2] = {5, 0};
    layer.buckets[3] = {5, 0};
    layer.buckets[4] = {5, 0};
    layer.buckets[5] = {5, 0};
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
    for (auto& b : layer.buckets) b = {0, 0};
    layer.buckets[6] = {0, 10};
    for (const auto stride : {2u, 4u}) {
        layer.index_byte_size = layer.index_count * stride;
        layer.index_byte_offset = 37 * stride;
        CHECK(scene.Apply(3, view, {}, {&section, 1}, id));
        CHECK(VisibleScene::Emit(scene.Layers()[0], 7, args) == 1);
        CHECK(args[0].Count == 60 && args[0].First == 37 && args[0].FirstInstance == 7);
        layer.index_byte_offset++;
        CHECK(!scene.Apply(3, view, {}, {&section, 1}, id));
        VisibleLayer direct{&section, &layer, 127u, 0u};
        CHECK(!VisibleScene::Emit(direct, 7, args));
    }
    layer.buckets[0] = {2, 2};
    CHECK(!scene.Apply(2, view, {}, {&section, 1}, id));

    // Verify strict VisibleScene validation (P2-03), atomic failure rollback (P3-02), and 360-degree residency (P2-04).
    {
        VisibleScene strict;
        luciora_world_view_desc originView{};
        originView.struct_size = sizeof(originView);
        for (int i = 0; i < 16; i += 5) {
            originView.projection[i] = originView.view_rotation[i] = originView.inv_view_rotation[i] = 1.0f;
        }
        luciora_terrain_section_desc front{};
        front.struct_size = sizeof(front);
        front.section_id = 1;
        front.origin[2] = 1;
        for (int a = 0; a < 3; ++a) {
            front.min_xyz[a] = -0.2f;
            front.max_xyz[a] = 0.2f;
        }
        front.layer_count = 1;
        auto& fl = front.layers[0];
        fl.struct_size = sizeof(fl);
        fl.heap_resource_id = 10;
        fl.layer = LUCIORA_SOLID;
        fl.format = LUCIORA_TERRAIN_VANILLA_PACKED;
        fl.face_count = 1;
        fl.index_count = 6;
        fl.byte_offset = 0;
        fl.byte_size = 160;
        fl.face_texel_offset = 0;
        fl.baked_texel_offset = 2;
        fl.buckets[6] = {0, 1};

        uint32_t vis1[] = {1};
        CHECK(strict.Apply(10, originView, {}, {&front, 1}, vis1));

        // P2-03: duplicate visible IDs, duplicate layers in one section, and 0-baked-quad VANILLA_PACKED must fail.
        uint32_t dupVis[] = {1, 1};
        CHECK(!strict.Apply(10, originView, {}, {}, dupVis));

        auto dupLayerSec = front;
        dupLayerSec.layer_count = 2;
        dupLayerSec.layers[1] = fl;
        CHECK(!strict.Apply(10, originView, {}, {&dupLayerSec, 1}, vis1));

        auto zeroBakedSec = front;
        zeroBakedSec.layers[0].byte_size = 32;
        CHECK(!strict.Apply(10, originView, {}, {&zeroBakedSec, 1}, vis1));

        auto badTexelSec = front;
        badTexelSec.layers[0].baked_texel_offset = 0;
        CHECK(!strict.Apply(10, originView, {}, {&badTexelSec, 1}, vis1));

        // P2-03: resource slice bounds on upsert and per-frame liveness check.
        struct MockResources {
            bool sliceOk = true;
            bool liveOk = true;
        } mock{};
        TerrainResourceValidator validator{
            &mock,
            [](void* ud, luciora_resource_id, uint64_t, uint64_t, bool) noexcept {
                return static_cast<MockResources*>(ud)->sliceOk;
            },
            [](void* ud, luciora_resource_id, bool) noexcept {
                return static_cast<MockResources*>(ud)->liveOk;
            },
        };
        mock.sliceOk = false;
        CHECK(!strict.Apply(10, originView, {}, {&front, 1}, vis1, &validator));
        mock.sliceOk = true;
        mock.liveOk = false;
        CHECK(!strict.Apply(10, originView, {}, {}, vis1, &validator));
        mock.liveOk = true;
        CHECK(strict.Apply(10, originView, {}, {}, vis1, &validator));

        // P3-02: failed Apply must not partially remove, mutate, or clear previous epoch state.
        CHECK(!strict.Apply(10, originView, vis1, {}, vis1));
        CHECK(strict.Apply(10, originView, {}, {}, vis1));
        CHECK(strict.Layers().size() == 1 && strict.Layers()[0].Section->origin[2] == 1);

        auto mutated = front;
        mutated.origin[0] = 100;
        uint32_t missingVis[] = {99};
        CHECK(!strict.Apply(10, originView, {}, {&mutated, 1}, missingVis));
        CHECK(strict.Apply(10, originView, {}, {}, vis1));
        CHECK(strict.Layers().size() == 1 && strict.Layers()[0].Section->origin[0] == 0);

        CHECK(!strict.Apply(11, originView, {}, {}, missingVis));
        CHECK(strict.Apply(10, originView, {}, {}, vis1));
        CHECK(strict.Layers().size() == 1 && strict.Layers()[0].Section->section_id == 1);

        // P2-04: 360-degree CollectResident finds resident sections behind the main camera even when omitted from main visible list.
        auto behind = front;
        behind.section_id = 2;
        behind.origin[2] = -1;
        behind.layer_count = 2;
        behind.layers[1] = fl;
        behind.layers[1].layer = LUCIORA_CUTOUT;
        const luciora_terrain_section_desc both[]{front, behind};
        CHECK(strict.Apply(12, originView, {}, both, vis1));
        CHECK(strict.Layers().size() == 1 && strict.Layers()[0].Section->section_id == 1);

        std::pmr::vector<VisibleLayer> rearSolid;
        strict.CollectResident(DepthView(originView, 2), LUCIORA_SOLID, rearSolid);
        CHECK(rearSolid.size() == 1 && rearSolid[0].Section->section_id == 2);

        std::pmr::vector<VisibleLayer> rearCutout;
        strict.CollectResident(DepthView(originView, 2), LUCIORA_CUTOUT, rearCutout);
        CHECK(rearCutout.size() == 1 && rearCutout[0].Section->section_id == 2 && rearCutout[0].Layer->layer == LUCIORA_CUTOUT);
    }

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
        slimLayer.buckets[3] = {1, 0};
        slimLayer.buckets[4] = {1, 0};
        slimLayer.buckets[5] = {1, 0};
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

        // Verify TITAN_CLUSTER_SOA packing: pure stripped baseColor (no brightness), exact dictQuadIndex,
        // ColdShadingStream, lossless float32 UVs, 64-quad cluster split across buckets, and order preservation.
        uint64_t titanMeasureBytes = 0u;
        CHECK(MeasureTerrainLayer(LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, LUCIORA_SOLID, src.size(), 2u, titanMeasureBytes));
        CHECK(titanMeasureBytes == 2u * 48u + 2u * 48u + TitanMaxClusters(LUCIORA_SOLID, 2u) * 16u);
        std::vector<uint8_t> titanDst(titanMeasureBytes, 0u);
        luciora_gpu_pack_terrain_result titanRes{};
        CHECK(PackTerrainLayer(LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, LUCIORA_SOLID, LUCIORA_GPU_PACK_EXTENDED_COLOR,
                               src.data(), src.size(), 2u, titanDst.data(), titanDst.size(), titanRes));
        CHECK(titanRes.format == LUCIORA_TERRAIN_TITAN_CLUSTER_SOA);
        // 2 faces in 2 distinct buckets (+Y and OTHER) -> exactly 2 clusters!
        CHECK(titanRes.packed_bytes == 2u * 48u + 2u * 48u + 2u * 16u);
        CHECK(titanRes.buckets[2].start_quad == 0u && titanRes.buckets[2].quad_count == 1u);
        CHECK(titanRes.buckets[6].start_quad == 1u && titanRes.buckets[6].quad_count == 1u);

        // Slot 0 (face 1, +Y, brightness=128) MUST retain pure un-darkened baseColor (255, 128, 64, 255) and dictQuadIndex=1!
        const uint32_t h0c0y = getU32(titanDst, 4u);
        const uint32_t h0c1y = getU32(titanDst, 12u);
        const uint32_t h0c2y = getU32(titanDst, 20u);
        const uint32_t h0c3y = getU32(titanDst, 28u);
        const uint32_t decodedDictIdx = (h0c0y >> 16u) | (h0c1y & 0xFFFF0000u);
        const uint32_t decodedBaseColor = (h0c2y >> 16u) | (h0c3y & 0xFFFF0000u);
        CHECK(decodedDictIdx == 1u);
        CHECK((decodedBaseColor & 255u) == 255u && ((decodedBaseColor >> 8u) & 255u) == 128u &&
              ((decodedBaseColor >> 16u) & 255u) == 64u && ((decodedBaseColor >> 24u) & 255u) == 255u);
        // ColdShadingStream slot 0 holds lightmap words (aw=0x12345678, bx=0x9ABCDEF0) and cardinal shade in cold.x[24..31]
        CHECK(getU32(titanDst, 64u + 8u) == 0x12345678u && getU32(titanDst, 64u + 12u) == 0x9ABCDEF0u);
        // Verify smooth AO + cardinal shade ratio packing/recovery (ao=(255,191,255,191), shade=0.5 -> az=(127,95,127,95)).
        {
            std::vector<uint8_t> shadeSrc(32u + 128u, 0u);
            const uint32_t g = packGrid(0);
            const uint32_t white = 0xFFFFFFFFu;
            const uint32_t az = 0x5F7F5F7Fu;
            const uint32_t bw = 0xBFFFBF00u | 0xFFu;
            const uint32_t bz = (3u << 16u) | 42u;
            std::memcpy(shadeSrc.data() + 0u, &g, 4u);
            std::memcpy(shadeSrc.data() + 4u, &white, 4u);
            std::memcpy(shadeSrc.data() + 8u, &az, 4u);
            std::memcpy(shadeSrc.data() + 24u, &bz, 4u);
            std::memcpy(shadeSrc.data() + 28u, &bw, 4u);
            for (uint32_t c = 0u; c < 4u; ++c) {
                const size_t base = 32u + c * 32u;
                for (uint32_t k = 0u; k < 5u; ++k) {
                    const float val = topQuad[c][k];
                    std::memcpy(shadeSrc.data() + base + k * 4u, &val, 4u);
                }
            }
            uint64_t sMax = 0u;
            CHECK(MeasureTerrainLayer(LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, LUCIORA_SOLID, shadeSrc.size(), 1u, sMax));
            std::vector<uint8_t> sDst(sMax, 0u);
            luciora_gpu_pack_terrain_result sRes{};
            CHECK(PackTerrainLayer(LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, LUCIORA_SOLID, LUCIORA_GPU_PACK_NONE,
                                   shadeSrc.data(), shadeSrc.size(), 1u, sDst.data(), sDst.size(), sRes));
            const uint32_t coldX = getU32(sDst, 32u);
            const uint32_t coldY = getU32(sDst, 36u);
            CHECK((coldX & 0xFFFFu) == 42u);
            CHECK(((coldX >> 16u) & 0xFFu) == 3u);
            const uint32_t shadeByte = (coldX >> 24u) & 0xFFu;
            CHECK(shadeByte == 127u);
            CHECK(coldY == bw);
            for (uint32_t c = 0u; c < 4u; ++c) {
                const float orig = static_cast<float>((az >> (8u * c)) & 255u) / 255.f;
                const float rec = (static_cast<float>((coldY >> (8u * c)) & 255u) / 255.f) * (static_cast<float>(shadeByte) / 255.f);
                CHECK(std::abs(orig - rec) <= (1.0f / 255.0f) + 1e-4f);
            }
        }
        // UVTintDict entry 1 preserves bit-exact 8192^2 UVs
        const size_t dict1Off = 96u + 48u;
        CHECK(getF32(titanDst, dict1Off + 0u) == u0 && getF32(titanDst, dict1Off + 4u) == v0);
        // ClusterTable entry 0 (+Y): startQuad=0, count=1 (minus1=0), bucket=2
        const uint32_t cluster0Meta = getU32(titanDst, 96u + 96u + 12u);
        CHECK((cluster0Meta & 0xFFFFFu) == 0u && ((cluster0Meta >> 20u) & 0x3Fu) == 0u && ((cluster0Meta >> 26u) & 0x3Fu) == 2u);
        // ClusterTable entry 1 (OTHER): startQuad=1, count=1, bucket=6
        const uint32_t cluster1Meta = getU32(titanDst, 96u + 96u + 16u + 12u);
        CHECK((cluster1Meta & 0xFFFFFu) == 1u && ((cluster1Meta >> 20u) & 0x3Fu) == 0u && ((cluster1Meta >> 26u) & 0x3Fu) == 6u);

        // Verify 65 faces in one bucket split into 2 clusters (64 + 1) and VisibleScene accepts/rejects sizes properly.
        {
            std::vector<uint8_t> manySrc(65u * 32u + 128u, 0u);
            for (uint32_t f = 0u; f < 65u; ++f) {
                const uint32_t off = f * 32u;
                const uint32_t g = packGrid(static_cast<int>(f % 16u));
                std::memcpy(manySrc.data() + off, &g, 4u);
                const uint32_t white = 0xFFFFFFFFu;
                std::memcpy(manySrc.data() + off + 4u, &white, 4u);
                std::memcpy(manySrc.data() + off + 8u, &white, 4u);
            }
            for (uint32_t c = 0u; c < 4u; ++c) {
                const size_t base = 65u * 32u + c * 32u;
                for (uint32_t k = 0u; k < 5u; ++k) {
                    const float val = topQuad[c][k];
                    std::memcpy(manySrc.data() + base + k * 4u, &val, 4u);
                }
            }
            uint64_t manyMax = 0u;
            CHECK(MeasureTerrainLayer(LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, LUCIORA_SOLID, manySrc.size(), 65u, manyMax));
            std::vector<uint8_t> manyDst(manyMax, 0u);
            luciora_gpu_pack_terrain_result manyRes{};
            CHECK(PackTerrainLayer(LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, LUCIORA_SOLID, LUCIORA_GPU_PACK_NONE,
                                   manySrc.data(), manySrc.size(), 65u, manyDst.data(), manyDst.size(), manyRes));
            // 65 * 48 + 1 * 48 + 2 * 16 = 3120 + 48 + 32 = 3200 bytes (~49.2 B/Quad!)
            CHECK(manyRes.packed_bytes == 65u * 48u + 48u + 2u * 16u);
            const size_t ctOff = 65u * 48u + 48u;
            const uint32_t c0 = getU32(manyDst, ctOff + 12u);
            const uint32_t c1 = getU32(manyDst, ctOff + 28u);
            CHECK((c0 & 0xFFFFFu) == 0u && ((c0 >> 20u) & 0x3Fu) == 63u);
            CHECK((c1 & 0xFFFFFu) == 64u && ((c1 >> 20u) & 0x3Fu) == 0u);

            auto titanSec = section;
            titanSec.section_id = 6u;
            auto& tl = titanSec.layers[0];
            tl.layer = LUCIORA_SOLID;
            tl.format = LUCIORA_TERRAIN_TITAN_CLUSTER_SOA;
            tl.face_count = 65u;
            tl.index_count = 65u * 6u;
            tl.index_resource_id = 0u;
            tl.index_byte_offset = 0u;
            tl.index_byte_size = 0u;
            tl.byte_offset = 16u;
            tl.byte_size = manyRes.packed_bytes;
            tl.face_texel_offset = 1u;
            tl.baked_texel_offset = 1u + 65u * 3u;
            std::copy_n(manyRes.buckets, LUCIORA_BUCKET_COUNT, tl.buckets);
            uint32_t titanId[] = {6u};
            CHECK(scene.Apply(5u, view, {}, {&titanSec, 1}, titanId));
            // Bad baked_texel_offset, undersized byte_size, and non-multiple-of-48 dictBytes must be rejected.
            tl.baked_texel_offset = 0u;
            CHECK(!scene.Apply(6u, view, {}, {&titanSec, 1}, titanId));
            tl.baked_texel_offset = 1u + 65u * 3u;
            tl.byte_size = TitanMinLayerBytes(65u) - 16u;
            CHECK(!scene.Apply(7u, view, {}, {&titanSec, 1}, titanId));
            tl.byte_size = manyRes.packed_bytes + 16u;
            CHECK(!scene.Apply(8u, view, {}, {&titanSec, 1}, titanId));
        }

        // Verify homogeneous clip-space barycentric reconstruction across camera plane (clip.w <= 0).
        {
            struct Vec3 {
                float x, y, z;
            };
            auto cross3 = [](Vec3 a, Vec3 b) -> Vec3 {
                return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
            };
            auto dot3 = [](Vec3 a, Vec3 b) -> float { return a.x * b.x + a.y * b.y + a.z * b.z; };
            const Vec3 c0{-0.5f, 0.25f, -0.25f};
            const Vec3 c1{0.5f, 0.25f, -0.25f};
            const Vec3 c2{0.5f, 0.25f, 0.75f};
            const Vec3 c3{-0.5f, 0.25f, 0.75f};
            const Vec3 p{0.0f, 0.5f, 1.0f};
            const Vec3 eDiag = cross3(c0, c2);
            const bool useTri1 = (dot3(eDiag, p) * dot3(eDiag, c3)) > 0.0f;
            CHECK(useTri1);
            const Vec3 t0 = c0;
            const Vec3 t1 = useTri1 ? c3 : c1;
            const Vec3 t2 = c2;
            const Vec3 e0 = cross3(t1, t2);
            const Vec3 e1 = cross3(t2, t0);
            const Vec3 e2 = cross3(t0, t1);
            const float u0 = dot3(e0, p);
            const float u1 = dot3(e1, p);
            const float u2 = dot3(e2, p);
            const float invS = 1.0f / (u0 + u1 + u2);
            const float l0 = u0 * invS;
            const float l1 = u1 * invS;
            const float l2 = u2 * invS;
            const float vCoord = l0 * 0.0f + l1 * 1.0f + l2 * 1.0f;
            CHECK(std::abs(vCoord - 0.75f) < 1e-5f);
        }

        // Translucent TITAN_CLUSTER_SOA preserves 0..N-1 order.
        CHECK(PackTerrainLayer(LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, LUCIORA_TRANSLUCENT, LUCIORA_GPU_PACK_EXTENDED_COLOR,
                               src.data(), src.size(), 2u, titanDst.data(), titanDst.size(), titanRes));
        CHECK(titanRes.buckets[6].start_quad == 0u && titanRes.buckets[6].quad_count == 2u);
        const uint32_t th0c0y = getU32(titanDst, 4u);
        const uint32_t th0c1y = getU32(titanDst, 12u);
        CHECK(((th0c0y >> 16u) | (th0c1y & 0xFFFF0000u)) == 0u);
    }

    // CP-0A: Dirty section extraction, atomic failure preservation, ortho/AABB 360-degree collection,
    // and multi-bucket TITAN_CLUSTER_SOA ClusterTexelOffset verification.
    {
        VisibleScene dirty;
        luciora_world_view_desc originView{};
        originView.struct_size = sizeof(originView);
        for (int i = 0; i < 16; i += 5) {
            originView.projection[i] = originView.view_rotation[i] = originView.inv_view_rotation[i] = 1.0f;
        }
        auto makeSec = [](uint32_t id, int32_t ox, int32_t oy, int32_t oz) {
            luciora_terrain_section_desc s{};
            s.struct_size = sizeof(s);
            s.section_id = id;
            s.origin[0] = ox;
            s.origin[1] = oy;
            s.origin[2] = oz;
            for (int a = 0; a < 3; ++a) {
                s.min_xyz[a] = 0.0f;
                s.max_xyz[a] = 1.0f;
            }
            s.layer_count = 1;
            auto& l = s.layers[0];
            l.struct_size = sizeof(l);
            l.heap_resource_id = 10;
            l.layer = LUCIORA_SOLID;
            l.format = LUCIORA_TERRAIN_VANILLA_PACKED;
            l.face_count = 1;
            l.index_count = 6;
            l.byte_offset = 0;
            l.byte_size = 160;
            l.face_texel_offset = 0;
            l.baked_texel_offset = 2;
            l.buckets[6] = {0, 1};
            return s;
        };

        const auto s1 = makeSec(1, 10, 0, 0);
        const auto s2 = makeSec(2, 0, 0, 0);
        const auto s3 = makeSec(3, -5, 2, 1);
        const auto s4 = makeSec(4, 0, 0, 0);  // shares origin with s2
        const luciora_terrain_section_desc initial[]{s1, s2, s3, s4};
        const uint32_t visAll[]{1, 2, 3, 4};

        // (2) First Apply: EpochChanged == true and DirtySections empty.
        CHECK(dirty.Apply(100, originView, {}, initial, visAll));
        CHECK(dirty.EpochChanged());
        CHECK(dirty.DirtySections().empty());

        // (1a) Rejected delta must preserve EpochChanged() == true and empty DirtySections().
        const uint32_t missingVis[]{99};
        CHECK(!dirty.Apply(100, originView, {}, {}, missingVis));
        CHECK(dirty.EpochChanged());
        CHECK(dirty.DirtySections().empty());

        // (3) Same-epoch remove, in-place update, remove+reuse move, silent move, and origin deduplication/merge.
        const uint32_t remIds[]{1, 3};
        const auto s2InPlace = makeSec(2, 0, 0, 0);
        const auto s3Moved = makeSec(3, 20, 0, 0);
        const auto s4Moved = makeSec(4, 30, 0, 0);
        const luciora_terrain_section_desc deltaUpdates[]{s2InPlace, s3Moved, s4Moved};
        const uint32_t visAfter[]{2, 3, 4};
        CHECK(dirty.Apply(100, originView, remIds, deltaUpdates, visAfter));
        CHECK(!dirty.EpochChanged());
        const auto boxes = dirty.DirtySections();
        const std::array<DirtySectionBox, 5> expected{{
            {{-5, 2, 1}, kDirtySectionRemoved},
            {{0, 0, 0}, kDirtySectionRemoved | kDirtySectionUpdated},
            {{10, 0, 0}, kDirtySectionRemoved},
            {{20, 0, 0}, kDirtySectionUpdated},
            {{30, 0, 0}, kDirtySectionUpdated},
        }};
        CHECK(boxes.size() == expected.size());
        CHECK(std::ranges::equal(boxes, expected));

        // (1b) Rejected delta must not pollute previous frame's EpochChanged() == false or DirtySections().
        const uint32_t dupVis[]{2, 2};
        CHECK(!dirty.Apply(100, originView, {}, {}, dupVis));
        CHECK(!dirty.EpochChanged());
        CHECK(dirty.DirtySections().size() == expected.size());
        CHECK(std::ranges::equal(dirty.DirtySections(), expected));

        // Rejected epoch change must also preserve previous state.
        CHECK(!dirty.Apply(101, originView, {}, {}, missingVis));
        CHECK(!dirty.EpochChanged());
        CHECK(std::ranges::equal(dirty.DirtySections(), expected));

        // Same-epoch view-only update clears DirtySections().
        CHECK(dirty.Apply(100, originView, {}, {}, visAfter));
        CHECK(!dirty.EpochChanged());
        CHECK(dirty.DirtySections().empty());

        // (2b) Valid epoch change sets EpochChanged() == true and clears DirtySections().
        CHECK(dirty.Apply(101, originView, {}, {&s1, 1}, {&s1.section_id, 1}));
        CHECK(dirty.EpochChanged());
        CHECK(dirty.DirtySections().empty());

        // (4) CollectResidentOrtho and CollectResidentAabb collect sections behind main camera without Mask culling.
        auto front = makeSec(1, 0, 0, 1);
        front.min_xyz[0] = -0.2f;
        front.min_xyz[1] = -0.2f;
        front.min_xyz[2] = -0.2f;
        front.max_xyz[0] = 0.2f;
        front.max_xyz[1] = 0.2f;
        front.max_xyz[2] = 0.2f;
        auto behind = front;
        behind.section_id = 2;
        behind.origin[2] = -1;
        behind.layer_count = 2;
        behind.layers[1] = behind.layers[0];
        behind.layers[1].layer = LUCIORA_CUTOUT;
        auto farSec = front;
        farSec.section_id = 3;
        farSec.origin[0] = 20000000;
        farSec.origin[2] = -5;
        const luciora_terrain_section_desc orthoSections[]{front, behind, farSec};
        const uint32_t mainVis[]{1};
        CHECK(dirty.Apply(102, originView, {}, orthoSections, mainVis));
        CHECK(VisibleScene::Mask(behind, originView) != 0x7Fu);

        std::pmr::vector<VisibleLayer> orthoOut;
        dirty.CollectResidentOrtho(DepthView(originView, 2), 0xFFu, LUCIORA_SOLID, orthoOut);
        CHECK(orthoOut.size() == 1 && orthoOut[0].Section->section_id == 2 && orthoOut[0].Mask == 0x7Fu);
        dirty.CollectResidentOrtho(DepthView(originView, 2), 0x05u, LUCIORA_CUTOUT, orthoOut);
        CHECK(orthoOut.size() == 1 && orthoOut[0].Section->section_id == 2 && orthoOut[0].Mask == 0x05u);

        std::pmr::vector<VisibleLayer> aabbOut;
        const int32_t boxMin[]{-2, -2, -2};
        const int32_t boxMax[]{2, 2, 2};
        dirty.CollectResidentAabb(boxMin, boxMax, 0xFFu, LUCIORA_SOLID, aabbOut);
        CHECK(aabbOut.size() == 2);
        CHECK(aabbOut[0].Section->section_id == 1 && aabbOut[0].Mask == 0x7Fu);
        CHECK(aabbOut[1].Section->section_id == 2 && aabbOut[1].Mask == 0x7Fu);

        const int32_t invMin[]{5, 0, 0};
        const int32_t invMax[]{-5, 0, 0};
        dirty.CollectResidentAabb(invMin, invMax, 0x7Fu, LUCIORA_SOLID, aabbOut);
        CHECK(aabbOut.empty());

        const int32_t farMin[]{19999999, -1, -6};
        const int32_t farMax[]{20000001, 1, -4};
        dirty.CollectResidentAabb(farMin, farMax, 0x2Au, LUCIORA_SOLID, aabbOut);
        CHECK(aabbOut.size() == 1 && aabbOut[0].Section->section_id == 3 && aabbOut[0].Mask == 0x2Au);

        // Boundary 1: same-frame removed + updates reusing the same section_id with unchanged origin merges to 1 entry
        // and preserves out-of-[0,16] min_xyz/max_xyz bounds via per-axis min/max union.
        {
            auto sameId = makeSec(2, 0, 0, -1);
            sameId.min_xyz[0] = -4.0f;
            sameId.min_xyz[1] = -2.0f;
            sameId.min_xyz[2] = 0.0f;
            sameId.max_xyz[0] = 20.0f;
            sameId.max_xyz[1] = 18.0f;
            sameId.max_xyz[2] = 16.0f;
            const uint32_t remSame[]{2};
            const uint32_t visSame[]{2};
            CHECK(dirty.Apply(102, originView, remSame, {&sameId, 1}, visSame));
            CHECK(!dirty.EpochChanged());
            const auto merged = dirty.DirtySections();
            CHECK(merged.size() == 1u);
            CHECK(merged[0].Origin[0] == 0 && merged[0].Origin[1] == 0 && merged[0].Origin[2] == -1);
            CHECK(merged[0].Flags == (kDirtySectionRemoved | kDirtySectionUpdated));
            CHECK(merged[0].MinLocal[0] == -4.0f && merged[0].MinLocal[1] == -2.0f && merged[0].MinLocal[2] == -0.2f);
            CHECK(merged[0].MaxLocal[0] == 20.0f && merged[0].MaxLocal[1] == 18.0f && merged[0].MaxLocal[2] == 16.0f);

            // Two sections sharing origin (0, 0, -1) with asymmetric out-of-[0,16] overhangs merge component-wise.
            auto sExtra = makeSec(5, 0, 0, -1);
            sExtra.min_xyz[0] = 0.0f;
            sExtra.min_xyz[1] = 0.0f;
            sExtra.min_xyz[2] = -3.0f;
            sExtra.max_xyz[0] = 16.0f;
            sExtra.max_xyz[1] = 16.0f;
            sExtra.max_xyz[2] = 22.0f;
            const uint32_t visBoth[]{2, 5};
            CHECK(dirty.Apply(102, originView, {}, {&sExtra, 1}, visBoth));
            const auto m1 = dirty.DirtySections();
            CHECK(m1.size() == 1u);
            CHECK(m1[0].MinLocal[2] == -3.0f && m1[0].MaxLocal[2] == 22.0f);

            auto sTrim = makeSec(2, 0, 0, -1);
            sTrim.min_xyz[0] = 1.0f;
            sTrim.min_xyz[1] = 1.0f;
            sTrim.min_xyz[2] = 1.0f;
            sTrim.max_xyz[0] = 5.0f;
            sTrim.max_xyz[1] = 5.0f;
            sTrim.max_xyz[2] = 5.0f;
            const uint32_t remExtra[]{5};
            const uint32_t visTrim[]{2};
            CHECK(dirty.Apply(102, originView, remExtra, {&sTrim, 1}, visTrim));
            const auto m2 = dirty.DirtySections();
            CHECK(m2.size() == 1u);
            CHECK(m2[0].Flags == (kDirtySectionRemoved | kDirtySectionUpdated));
            CHECK(m2[0].MinLocal[0] == -4.0f && m2[0].MinLocal[1] == -2.0f && m2[0].MinLocal[2] == -3.0f);
            CHECK(m2[0].MaxLocal[0] == 20.0f && m2[0].MaxLocal[1] == 18.0f && m2[0].MaxLocal[2] == 22.0f);
        }

        // Boundary 2: MC extreme coordinates (+/-29,999,984) under CollectResidentOrtho & CollectResidentAabb without overflow.
        {
            constexpr int32_t kWorldLimit = 29999984;
            auto posBorder = makeSec(1, kWorldLimit, 64, -kWorldLimit);
            auto negBorder = makeSec(2, -kWorldLimit, -64, kWorldLimit);
            const luciora_terrain_section_desc borders[]{posBorder, negBorder};
            CHECK(dirty.Apply(103, originView, {}, borders, {&posBorder.section_id, 1}));

            auto posOrthoView = originView;
            posOrthoView.camera_block[0] = kWorldLimit;
            posOrthoView.camera_block[1] = 64;
            posOrthoView.camera_block[2] = -kWorldLimit;
            dirty.CollectResidentOrtho(posOrthoView, 0x3Fu, LUCIORA_SOLID, orthoOut);
            CHECK(orthoOut.size() == 1u && orthoOut[0].Section->section_id == 1u && orthoOut[0].Mask == 0x3Fu);

            auto negOrthoView = originView;
            negOrthoView.camera_block[0] = -kWorldLimit;
            negOrthoView.camera_block[1] = -64;
            negOrthoView.camera_block[2] = kWorldLimit;
            dirty.CollectResidentOrtho(negOrthoView, 0x15u, LUCIORA_SOLID, orthoOut);
            CHECK(orthoOut.size() == 1u && orthoOut[0].Section->section_id == 2u && orthoOut[0].Mask == 0x15u);

            const int32_t posMin[]{kWorldLimit - 1, 63, -kWorldLimit - 1};
            const int32_t posMax[]{kWorldLimit + 2, 66, -kWorldLimit + 2};
            dirty.CollectResidentAabb(posMin, posMax, 0x22u, LUCIORA_SOLID, aabbOut);
            CHECK(aabbOut.size() == 1u && aabbOut[0].Section->section_id == 1u && aabbOut[0].Mask == 0x22u);

            const int32_t negMin[]{-kWorldLimit - 1, -65, kWorldLimit - 1};
            const int32_t negMax[]{-kWorldLimit + 2, -62, kWorldLimit + 2};
            dirty.CollectResidentAabb(negMin, negMax, 0x41u, LUCIORA_SOLID, aabbOut);
            CHECK(aabbOut.size() == 1u && aabbOut[0].Section->section_id == 2u && aabbOut[0].Mask == 0x41u);
        }

        // Boundary 3: layer isolation and LUCIORA_TRANSLUCENT forcing Mask == 0x7Fu in CollectResidentOrtho / CollectResidentAabb.
        {
            auto transSec = makeSec(1, 0, 0, 0);
            transSec.layer_count = 1;
            auto& tl = transSec.layers[0];
            tl.layer = LUCIORA_TRANSLUCENT;
            tl.index_resource_id = 11;
            tl.index_byte_offset = 0;
            tl.index_byte_size = 24;
            CHECK(dirty.Apply(104, originView, {}, {&transSec, 1}, {&transSec.section_id, 1}));

            dirty.CollectResidentOrtho(originView, 0x05u, LUCIORA_SOLID, orthoOut);
            CHECK(orthoOut.empty());
            dirty.CollectResidentOrtho(originView, 0x05u, LUCIORA_CUTOUT, orthoOut);
            CHECK(orthoOut.empty());
            dirty.CollectResidentOrtho(originView, 0x05u, LUCIORA_TRANSLUCENT, orthoOut);
            CHECK(orthoOut.size() == 1u && orthoOut[0].Mask == 0x7Fu);

            const int32_t tMin[]{-1, -1, -1};
            const int32_t tMax[]{2, 2, 2};
            dirty.CollectResidentAabb(tMin, tMax, 0x05u, LUCIORA_SOLID, aabbOut);
            CHECK(aabbOut.empty());
            dirty.CollectResidentAabb(tMin, tMax, 0x05u, LUCIORA_TRANSLUCENT, aabbOut);
            CHECK(aabbOut.size() == 1u && aabbOut[0].Mask == 0x7Fu);
        }

        // (5) Multi-bucket TITAN_CLUSTER_SOA ClusterTable lookup via clusterTableBaseTexel + bucketClusterOffset.
        auto quantize = [](float c) -> uint16_t {
            const float scaled = (c - kVanillaSlimOriginBias) * kVanillaSlimPosScale;
            return static_cast<uint16_t>(std::lround(scaled));
        };
        auto packGrid = [](int block) -> uint32_t { return static_cast<uint32_t>((block * 15 + 7) & 255); };
        const uint32_t topFaceCount = 65u;
        const uint32_t totalFaces = topFaceCount + 1u;
        std::vector<uint8_t> mbSrc(totalFaces * 32u + 2u * 128u, 0u);
        const uint32_t white = 0xFFFFFFFFu;
        for (uint32_t f = 0u; f < topFaceCount; ++f) {
            const uint32_t off = f * 32u;
            const uint32_t g = packGrid(static_cast<int>(f % 4u)) | (packGrid(0) << 8u) | (packGrid(0) << 16u);
            std::memcpy(mbSrc.data() + off + 0u, &g, 4u);
            std::memcpy(mbSrc.data() + off + 4u, &white, 4u);
            std::memcpy(mbSrc.data() + off + 8u, &white, 4u);
            const uint32_t bakedIdx = 0u;
            std::memcpy(mbSrc.data() + off + 20u, &bakedIdx, 4u);
        }
        {
            const uint32_t off = topFaceCount * 32u;
            const uint32_t g = packGrid(2) | (packGrid(1) << 8u) | (packGrid(0) << 16u);
            std::memcpy(mbSrc.data() + off + 0u, &g, 4u);
            std::memcpy(mbSrc.data() + off + 4u, &white, 4u);
            std::memcpy(mbSrc.data() + off + 8u, &white, 4u);
            const uint32_t bakedIdx = 1u;
            std::memcpy(mbSrc.data() + off + 20u, &bakedIdx, 4u);
        }
        const std::array<std::array<float, 5>, 4> topQuad{{
            {0.0625f, 1.0f, 0.0625f, 0.1f, 0.2f},
            {0.0625f, 1.0f, 0.9375f, 0.1f, 0.3f},
            {0.9375f, 1.0f, 0.9375f, 0.2f, 0.3f},
            {0.9375f, 1.0f, 0.0625f, 0.2f, 0.2f},
        }};
        const std::array<std::array<float, 5>, 4> slopedQuad{{
            {0.0f, 0.0f, 0.0f, 0.4f, 0.5f},
            {1.0f, 0.5f, 0.0f, 0.5f, 0.5f},
            {1.0f, 1.0f, 1.0f, 0.5f, 0.6f},
            {0.0f, 0.5f, 1.0f, 0.4f, 0.6f},
        }};
        for (uint32_t c = 0u; c < 4u; ++c) {
            const size_t b0 = totalFaces * 32u + c * 32u;
            const size_t b1 = totalFaces * 32u + 128u + c * 32u;
            for (uint32_t k = 0u; k < 5u; ++k) {
                std::memcpy(mbSrc.data() + b0 + k * 4u, &topQuad[c][k], 4u);
                std::memcpy(mbSrc.data() + b1 + k * 4u, &slopedQuad[c][k], 4u);
            }
        }
        uint64_t mbMax = 0u;
        CHECK(MeasureTerrainLayer(LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, LUCIORA_SOLID, mbSrc.size(), totalFaces, mbMax));
        std::vector<uint8_t> mbDst(mbMax, 0u);
        luciora_gpu_pack_terrain_result mbRes{};
        CHECK(PackTerrainLayer(LUCIORA_GPU_TERRAIN_LAYOUT_TITAN_CLUSTER_SOA, LUCIORA_SOLID, LUCIORA_GPU_PACK_NONE,
                               mbSrc.data(), mbSrc.size(), totalFaces, mbDst.data(), mbDst.size(), mbRes));
        CHECK(mbRes.buckets[2].start_quad == 0u && mbRes.buckets[2].quad_count == 65u);
        CHECK(mbRes.buckets[6].start_quad == 65u && mbRes.buckets[6].quad_count == 1u);

        constexpr uint64_t kByteOffset = 64u;
        uint32_t totalLayerClusters = 0u;
        for (uint32_t b = 0u; b < LUCIORA_BUCKET_COUNT; ++b) {
            totalLayerClusters += (mbRes.buckets[b].quad_count + 63u) / 64u;
        }
        CHECK(totalLayerClusters == 3u);
        const uint32_t clusterTableBaseTexel =
            static_cast<uint32_t>((kByteOffset + mbRes.packed_bytes) / 16u - totalLayerClusters);

        auto readWordAtTexel = [&](uint32_t texelOffset) -> std::array<uint32_t, 4> {
            const uint64_t localByte = uint64_t(texelOffset) * 16u - kByteOffset;
            std::array<uint32_t, 4> w{};
            std::memcpy(w.data(), mbDst.data() + localByte, sizeof(w));
            return w;
        };
        auto checkEntry = [&](uint32_t clusterIdx,
                              const std::array<uint16_t, 3>& expMin,
                              const std::array<uint16_t, 3>& expMax,
                              uint32_t startQuad,
                              uint32_t qCount,
                              uint32_t bucket) -> bool {
            const auto w = readWordAtTexel(clusterTableBaseTexel + clusterIdx);
            const uint32_t expW0 = uint32_t(expMin[0]) | (uint32_t(expMin[1]) << 16u);
            const uint32_t expW1 = uint32_t(expMin[2]) | (uint32_t(expMax[0]) << 16u);
            const uint32_t expW2 = uint32_t(expMax[1]) | (uint32_t(expMax[2]) << 16u);
            const uint32_t expW3 = (startQuad & 0xFFFFFu) | (((qCount - 1u) & 0x3Fu) << 20u) | ((bucket & 0x3Fu) << 26u);
            return w[0] == expW0 && w[1] == expW1 && w[2] == expW2 && w[3] == expW3;
        };

        // Cluster 0: bucket 2, quads 0..63 (grid x spans 0..3 -> x in [0.0625, 3.9375], y=1.0, z in [0.0625, 0.9375])
        CHECK(checkEntry(0u,
                         {quantize(0.0625f), quantize(1.0f), quantize(0.0625f)},
                         {quantize(3.9375f), quantize(1.0f), quantize(0.9375f)},
                         0u, 64u, 2u));
        // Cluster 1: bucket 2, quad 64 (grid x = 64 % 4 = 0)
        CHECK(checkEntry(1u,
                         {quantize(0.0625f), quantize(1.0f), quantize(0.0625f)},
                         {quantize(0.9375f), quantize(1.0f), quantize(0.9375f)},
                         64u, 1u, 2u));
        // Cluster 2: bucket 6, quad 65 (sloped at grid x=2, y=1, z=0)
        const uint32_t skipBucket2 = (mbRes.buckets[2].quad_count + 63u) / 64u;
        CHECK(skipBucket2 == 2u);
        CHECK(checkEntry(skipBucket2,
                         {quantize(2.0f), quantize(1.0f), quantize(0.0f)},
                         {quantize(3.0f), quantize(2.0f), quantize(1.0f)},
                         65u, 1u, 6u));
    }

    // Verify VisibleScene::CollectResidentRects2D single-pass multi-rect query equivalence with CollectResidentAabb.
    {
        VisibleScene multi;
        luciora_world_view_desc mv{};
        mv.struct_size = sizeof(mv);
        for (int i = 0; i < 16; i += 5) {
            mv.projection[i] = mv.view_rotation[i] = mv.inv_view_rotation[i] = 1.0f;
        }
        auto makeLayer = [](luciora_terrain_layer layerKind, uint32_t heapId) {
            luciora_terrain_layer_desc l{};
            l.struct_size = sizeof(l);
            l.layer = layerKind;
            l.heap_resource_id = heapId;
            l.face_count = 1u;
            l.byte_size = 160u;
            l.baked_texel_offset = 2u;
            l.index_count = 6u;
            l.buckets[6] = {0u, 1u};
            if (layerKind == LUCIORA_TRANSLUCENT) {
                l.index_resource_id = 100u;
                l.index_byte_size = 12u;
            }
            return l;
        };
        auto makeSec = [&](uint32_t id, int32_t ox, int32_t oy, int32_t oz,
                           float minX, float minY, float minZ, float maxX, float maxY, float maxZ,
                           bool hasSolid, bool hasCutout, bool hasTranslucent) {
            luciora_terrain_section_desc s{};
            s.struct_size = sizeof(s);
            s.section_id = id;
            s.origin[0] = ox;
            s.origin[1] = oy;
            s.origin[2] = oz;
            s.min_xyz[0] = minX;
            s.min_xyz[1] = minY;
            s.min_xyz[2] = minZ;
            s.max_xyz[0] = maxX;
            s.max_xyz[1] = maxY;
            s.max_xyz[2] = maxZ;
            if (hasSolid) s.layers[s.layer_count++] = makeLayer(LUCIORA_SOLID, 1u);
            if (hasCutout) s.layers[s.layer_count++] = makeLayer(LUCIORA_CUTOUT, 2u);
            if (hasTranslucent) s.layers[s.layer_count++] = makeLayer(LUCIORA_TRANSLUCENT, 3u);
            return s;
        };

        std::vector<luciora_terrain_section_desc> secs;
        // Grid of sections across negative and positive coordinates with mixed layers.
        uint32_t nextId = 1u;
        for (int32_t gz = -48; gz <= 48; gz += 16) {
            for (int32_t gx = -48; gx <= 48; gx += 16) {
                const bool s = ((nextId % 3u) != 0u);
                const bool c = ((nextId % 2u) == 0u);
                const bool t = (!s && !c) || ((nextId % 5u) == 0u);
                secs.push_back(makeSec(nextId++, gx, 0, gz, 0.0f, 0.0f, 0.0f, 16.0f, 16.0f, 16.0f, s, c, t));
            }
        }
        // Fractional gap section strictly inside (10.2, 10.8) in X to verify non-touching integer rects
        // [0, 10] and [11, 20] are never falsely bridged across the (10, 11) gap.
        secs.push_back(makeSec(nextId++, 10, 0, 0, 0.2f, 0.0f, 0.2f, 0.8f, 4.0f, 0.8f, true, true, false));
        // Out-of-Y-range sections (below minY and above maxY).
        secs.push_back(makeSec(nextId++, 0, -200, 0, 0.0f, 0.0f, 0.0f, 16.0f, 16.0f, 16.0f, true, true, false));
        secs.push_back(makeSec(nextId++, 0, 200, 0, 0.0f, 0.0f, 0.0f, 16.0f, 16.0f, 16.0f, true, true, false));
        // Translucent-only section at origin (must never appear in solid or cutout).
        secs.push_back(makeSec(nextId++, 0, 0, 0, 0.0f, 0.0f, 0.0f, 8.0f, 8.0f, 8.0f, false, false, true));

        CHECK(multi.Apply(1u, mv, {}, secs, {}));

        std::pmr::unsynchronized_pool_resource scratchPool;
        auto verifyAgainstAabb = [&](std::span<const BlockRect2D> rects, int32_t minY, int32_t maxY, uint32_t mask) -> bool {
            std::pmr::vector<VisibleLayer> gotSolid(&scratchPool);
            std::pmr::vector<VisibleLayer> gotCutout(&scratchPool);
            // Pre-populate to ensure CollectResidentRects2D clears existing contents even on early exit.
            gotSolid.push_back({nullptr, nullptr, 0u, 0u});
            gotCutout.push_back({nullptr, nullptr, 0u, 0u});
            multi.CollectResidentRects2D(rects, minY, maxY, mask, gotSolid, gotCutout, &scratchPool);

            std::pmr::vector<VisibleLayer> expSolid(&scratchPool);
            std::pmr::vector<VisibleLayer> expCutout(&scratchPool);
            std::pmr::vector<VisibleLayer> tmp(&scratchPool);
            auto dedup = [](std::pmr::vector<VisibleLayer>& v) {
                std::sort(v.begin(), v.end(), [](const VisibleLayer& a, const VisibleLayer& b) noexcept {
                    return a.Section->section_id < b.Section->section_id;
                });
                v.erase(std::unique(v.begin(), v.end(), [](const VisibleLayer& a, const VisibleLayer& b) noexcept {
                            return a.Section->section_id == b.Section->section_id;
                        }),
                        v.end());
            };
            for (const auto& r : rects) {
                const int32_t bMin[3]{r.MinX, minY, r.MinZ};
                const int32_t bMax[3]{r.MaxX, maxY, r.MaxZ};
                multi.CollectResidentAabb(bMin, bMax, mask, LUCIORA_SOLID, tmp);
                expSolid.insert(expSolid.end(), tmp.begin(), tmp.end());
                multi.CollectResidentAabb(bMin, bMax, mask, LUCIORA_CUTOUT, tmp);
                expCutout.insert(expCutout.end(), tmp.begin(), tmp.end());
            }
            dedup(expSolid);
            dedup(expCutout);

            if (gotSolid.size() != expSolid.size() || gotCutout.size() != expCutout.size()) return false;
            for (size_t i = 0u; i < gotSolid.size(); ++i) {
                if (gotSolid[i].Section != expSolid[i].Section ||
                    gotSolid[i].Layer != expSolid[i].Layer ||
                    gotSolid[i].Mask != expSolid[i].Mask ||
                    gotSolid[i].Order != expSolid[i].Order) {
                    return false;
                }
                if (i > 0u && gotSolid[i - 1u].Section->section_id >= gotSolid[i].Section->section_id) return false;
            }
            for (size_t i = 0u; i < gotCutout.size(); ++i) {
                if (gotCutout[i].Section != expCutout[i].Section ||
                    gotCutout[i].Layer != expCutout[i].Layer ||
                    gotCutout[i].Mask != expCutout[i].Mask ||
                    gotCutout[i].Order != expCutout[i].Order) {
                    return false;
                }
                if (i > 0u && gotCutout[i - 1u].Section->section_id >= gotCutout[i].Section->section_id) return false;
            }
            return true;
        };

        // 1. Empty rects and inverted Y / inverted rects.
        CHECK(verifyAgainstAabb({}, -64, 64, 0x7Fu));
        const BlockRect2D invalidRects[]{{10, 0, 5, 10}, {0, 20, 10, 15}};
        CHECK(verifyAgainstAabb(invalidRects, -64, 64, 0x7Fu));
        const BlockRect2D singleRect[]{{-32, -32, 32, 32}};
        CHECK(verifyAgainstAabb(singleRect, 64, -64, 0x7Fu));

        // 2. Single valid rect fast path + mask clamping.
        CHECK(verifyAgainstAabb(singleRect, -32, 32, 0x155u));

        // 3. Overlapping, duplicate, touching-edge, contained, negative, and invalid mixed rects.
        const BlockRect2D complexRects[]{
            {-40, -40, -10, -10},
            {-40, -40, -10, -10},  // exact duplicate
            {-10, -40, 12, -10},   // touches previous on X=-10 with identical Z span
            {-35, -35, -20, -20},  // strictly contained
            {20, 5, 10, 20},       // inverted X (ignored)
            {0, 24, 16, 40},       // disjoint positive
            {0, 40, 16, 56},       // touches previous on Z=40 with identical X span
            {-48, 30, -32, 48},    // negative X, positive Z
        };
        CHECK(verifyAgainstAabb(complexRects, -16, 32, 0x7Fu));

        // 4. Fractional gap test: [0, 10] and [11, 20] must NOT hit the section inside (10.2, 10.8).
        const BlockRect2D gapRects[]{
            {0, 0, 10, 10},
            {11, 0, 20, 10},
        };
        CHECK(verifyAgainstAabb(gapRects, -16, 32, 0x7Fu));
        std::pmr::vector<VisibleLayer> gapSolid(&scratchPool);
        std::pmr::vector<VisibleLayer> gapCutout(&scratchPool);
        multi.CollectResidentRects2D(gapRects, -16, 32, 0x7Fu, gapSolid, gapCutout, &scratchPool);
        const uint32_t gapSecId = nextId - 4u;
        for (const auto& l : gapSolid) CHECK(l.Section->section_id != gapSecId);
        for (const auto& l : gapCutout) CHECK(l.Section->section_id != gapSecId);
    }

    // Verify TitanResidentClusterHeaps reference counting (Vanilla L3 O(1) skip) and CheckResident360 atomic liveness.
    {
        VisibleScene resScene;
        luciora_world_view_desc rv{};
        rv.struct_size = sizeof(rv);
        for (int i = 0; i < 16; i += 5) {
            rv.projection[i] = rv.view_rotation[i] = rv.inv_view_rotation[i] = 1.0f;
        }
        auto makeVanillaLayer = [](luciora_terrain_layer kind, luciora_terrain_format fmt, uint64_t heapId) {
            luciora_terrain_layer_desc l{};
            l.struct_size = sizeof(l);
            l.layer = kind;
            l.format = fmt;
            l.heap_resource_id = heapId;
            l.face_count = 1u;
            l.index_count = 6u;
            l.byte_offset = 0u;
            l.byte_size = (fmt == LUCIORA_TERRAIN_VANILLA_SLIM) ? 80u : 160u;
            l.face_texel_offset = 0u;
            l.baked_texel_offset = (fmt == LUCIORA_TERRAIN_VANILLA_SLIM) ? 0u : 2u;
            l.buckets[6] = {0u, 1u};
            if (kind == LUCIORA_TRANSLUCENT) {
                l.index_resource_id = 90u;
                l.index_byte_size = 12u;
            }
            return l;
        };
        auto makeTitanLayer = [](luciora_terrain_layer kind, uint64_t heapId, uint64_t indexId = 0u) {
            luciora_terrain_layer_desc l{};
            l.struct_size = sizeof(l);
            l.layer = kind;
            l.format = LUCIORA_TERRAIN_TITAN_CLUSTER_SOA;
            l.heap_resource_id = heapId;
            l.face_count = 1u;
            l.index_count = 6u;
            l.byte_offset = 0u;
            l.byte_size = TitanMinLayerBytes(1u);
            l.face_texel_offset = 0u;
            l.baked_texel_offset = 3u;
            l.buckets[6] = {0u, 1u};
            if (kind == LUCIORA_TRANSLUCENT) {
                l.index_resource_id = indexId;
                l.index_byte_size = 12u;
            }
            return l;
        };
        auto wrapSec = [](uint32_t id, int32_t ox, std::initializer_list<luciora_terrain_layer_desc> layers) {
            luciora_terrain_section_desc s{};
            s.struct_size = sizeof(s);
            s.section_id = id;
            s.origin[0] = ox;
            for (int a = 0; a < 3; ++a) {
                s.min_xyz[a] = 0.0f;
                s.max_xyz[a] = 16.0f;
            }
            for (const auto& l : layers) {
                s.layers[s.layer_count++] = l;
            }
            return s;
        };

        // 1. Vanilla PACKED/SLIM and Titan TRANSLUCENT must keep TitanResidentClusterHeaps empty.
        const auto vPacked = wrapSec(1u, 0, {makeVanillaLayer(LUCIORA_SOLID, LUCIORA_TERRAIN_VANILLA_PACKED, 10u)});
        const auto vSlim = wrapSec(2u, 16, {makeVanillaLayer(LUCIORA_CUTOUT, LUCIORA_TERRAIN_VANILLA_SLIM, 11u)});
        const auto tTrans = wrapSec(3u, 32, {makeTitanLayer(LUCIORA_TRANSLUCENT, 12u, 90u)});
        const luciora_terrain_section_desc nonClusterSecs[]{vPacked, vSlim, tTrans};
        const uint32_t vis1[]{1u};
        CHECK(resScene.Apply(199u, rv, {}, nonClusterSecs, vis1));
        CHECK(resScene.TitanResidentClusterHeaps().empty());

        // 2. Reference counting across multiple layers/sections, remove+reuse, and epoch reset.
        const auto tSec1 = wrapSec(1u, 0, {makeTitanLayer(LUCIORA_SOLID, 20u), makeTitanLayer(LUCIORA_CUTOUT, 10u)});
        const auto tSec2 = wrapSec(2u, -16, {makeTitanLayer(LUCIORA_SOLID, 10u), makeTitanLayer(LUCIORA_TRANSLUCENT, 30u, 40u)});
        const luciora_terrain_section_desc titanInit[]{tSec1, tSec2};
        CHECK(resScene.Apply(200u, rv, {}, titanInit, vis1));
        const luciora_resource_id exp10_20[]{10u, 20u};
        CHECK(std::ranges::equal(resScene.TitanResidentClusterHeaps(), exp10_20));

        // Removing section 2 drops one ref on heap 10, but section 1 CUTOUT keeps heap 10 alive.
        const uint32_t rem2[]{2u};
        CHECK(resScene.Apply(200u, rv, rem2, {}, vis1));
        CHECK(std::ranges::equal(resScene.TitanResidentClusterHeaps(), exp10_20));

        // Updating section 1 to a single SOLID layer on heap 30 retires both heap 10 and heap 20.
        const auto tSec1Migrated = wrapSec(1u, 0, {makeTitanLayer(LUCIORA_SOLID, 30u)});
        CHECK(resScene.Apply(200u, rv, {}, {&tSec1Migrated, 1u}, vis1));
        const luciora_resource_id exp30[]{30u};
        CHECK(std::ranges::equal(resScene.TitanResidentClusterHeaps(), exp30));

        // Same-delta remove + update on the same section_id=1 must not double-subtract heap 30.
        const uint32_t rem1[]{1u};
        const auto tSec1Reused = wrapSec(1u, 0, {makeTitanLayer(LUCIORA_SOLID, 40u)});
        CHECK(resScene.Apply(200u, rv, rem1, {&tSec1Reused, 1u}, vis1));
        const luciora_resource_id exp40[]{40u};
        CHECK(std::ranges::equal(resScene.TitanResidentClusterHeaps(), exp40));

        // Epoch reset to Vanilla clears TitanResidentClusterHeaps.
        CHECK(resScene.Apply(201u, rv, {}, {&vPacked, 1u}, vis1));
        CHECK(resScene.TitanResidentClusterHeaps().empty());

        // 3. CheckResident360 per-frame behind-camera liveness + MaxTitanClusterPages + atomic state preservation.
        struct LiveTable {
            std::vector<luciora_resource_id> TexelIds;
            std::vector<luciora_resource_id> IndexIds;
            bool HasTexel(luciora_resource_id id) const noexcept {
                return std::ranges::find(TexelIds, id) != TexelIds.end();
            }
            bool HasIndex(luciora_resource_id id) const noexcept {
                return std::ranges::find(IndexIds, id) != IndexIds.end();
            }
        } live{{1u, 2u, 3u, 5u}, {4u}};

        TerrainResourceValidator l3Validator{
            &live,
            [](void* ud, luciora_resource_id id, uint64_t, uint64_t, bool indexBuf) noexcept {
                const auto* t = static_cast<const LiveTable*>(ud);
                return indexBuf ? t->HasIndex(id) : t->HasTexel(id);
            },
            [](void* ud, luciora_resource_id id, bool indexBuf) noexcept {
                const auto* t = static_cast<const LiveTable*>(ud);
                return indexBuf ? t->HasIndex(id) : t->HasTexel(id);
            },
            true,
            2u};

        const auto frontA = wrapSec(1u, 0, {makeTitanLayer(LUCIORA_SOLID, 1u)});
        const auto rearB = wrapSec(2u, -32, {makeTitanLayer(LUCIORA_CUTOUT, 2u), makeTitanLayer(LUCIORA_TRANSLUCENT, 3u, 4u)});
        const luciora_terrain_section_desc pairAB[]{frontA, rearB};
        CHECK(resScene.Apply(202u, rv, {}, pairAB, vis1, &l3Validator));
        const luciora_resource_id exp1_2[]{1u, 2u};
        CHECK(std::ranges::equal(resScene.TitanResidentClusterHeaps(), exp1_2));

        // Establish non-trivial same-epoch DirtySections and DirtyGeneration == 1 before testing rejected frames.
        const auto frontAMoved = wrapSec(1u, 16, {makeTitanLayer(LUCIORA_SOLID, 1u)});
        CHECK(resScene.Apply(202u, rv, {}, {&frontAMoved, 1u}, vis1, &l3Validator));
        CHECK(!resScene.EpochChanged() && resScene.DirtyGeneration() == 1u && resScene.DirtySections().size() == 2u);

        const auto frontABadDelta = wrapSec(1u, 96, {makeTitanLayer(LUCIORA_SOLID, 1u)});
        auto assertPreserved = [&]() -> bool {
            if (resScene.Epoch() != 202u || resScene.EpochChanged() || resScene.DirtyGeneration() != 1u) return false;
            if (resScene.DirtySections().size() != 2u || resScene.DirtySections()[0].Origin[0] != 0 ||
                resScene.DirtySections()[1].Origin[0] != 16) {
                return false;
            }
            if (resScene.Layers().size() != 1u || resScene.Layers()[0].Section->origin[0] != 16) return false;
            if (!std::ranges::equal(resScene.TitanResidentClusterHeaps(), exp1_2)) return false;
            std::pmr::vector<VisibleLayer> rearCheck;
            const int32_t bMin[]{-40, -1, -1};
            const int32_t bMax[]{-10, 17, 17};
            resScene.CollectResidentAabb(bMin, bMax, 0x7Fu, LUCIORA_CUTOUT, rearCheck);
            return rearCheck.size() == 1u && rearCheck[0].Section->section_id == 2u;
        };

        // (a) Behind-camera Titan page (id=2) omitted from ResourceTable -> rejected atomically before commit.
        live.TexelIds = {1u, 3u, 5u};
        CHECK(!resScene.Apply(202u, rv, {}, {&frontABadDelta, 1u}, vis1, &l3Validator));
        CHECK(assertPreserved());

        // (b) Behind-camera Titan page (id=2) present only as INDEX buffer (missing TEXEL usage) -> rejected atomically.
        live.IndexIds = {2u, 4u};
        CHECK(!resScene.Apply(202u, rv, {}, {&frontABadDelta, 1u}, vis1, &l3Validator));
        CHECK(assertPreserved());

        // (c) Behind-camera translucent index buffer (id=4) missing -> rejected atomically.
        live.TexelIds = {1u, 2u, 3u, 5u};
        live.IndexIds = {};
        CHECK(!resScene.Apply(202u, rv, {}, {&frontABadDelta, 1u}, vis1, &l3Validator));
        CHECK(assertPreserved());

        // (d) Exceeding MaxTitanClusterPages (2 -> 3 distinct Titan pages) -> rejected atomically before commit.
        live.IndexIds = {4u};
        const auto extraC = wrapSec(3u, 32, {makeTitanLayer(LUCIORA_SOLID, 5u)});
        CHECK(!resScene.Apply(202u, rv, {}, {&extraC, 1u}, vis1, &l3Validator));
        CHECK(assertPreserved());

        // (e) Removing behind-camera section 2 in the SAME frame that its pages (2, 3, 4) retire must succeed.
        live.TexelIds = {1u};
        live.IndexIds = {};
        CHECK(resScene.Apply(202u, rv, rem2, {}, vis1, &l3Validator));
        const luciora_resource_id exp1[]{1u};
        CHECK(std::ranges::equal(resScene.TitanResidentClusterHeaps(), exp1));

        // (f) View-bobbing projection translation shifts effective optical center for VisibleScene::Mask,
        // and non-perspective projections conservatively retain 0x7Fu on TITAN_CLUSTER_SOA layers.
        luciora_world_view_desc perspBob{};
        perspBob.struct_size = sizeof(perspBob);
        perspBob.projection[0] = 1.0f;
        perspBob.projection[5] = 1.0f;
        perspBob.projection[11] = -1.0f;
        perspBob.projection[14] = 0.1f;
        perspBob.projection[13] = -0.40f;  // Effective eye shifted to y = +0.40 above raw camera y = 0.0.
        for (int i = 0; i < 16; i += 5) {
            perspBob.view_rotation[i] = perspBob.inv_view_rotation[i] = 1.0f;
        }
        float bobEye[3]{};
        CHECK(ComputeBackfaceEyeOffset(perspBob, bobEye));
        CHECK(std::abs(bobEye[0]) < 1.0e-6f && std::abs(bobEye[1] - 0.40f) < 1.0e-6f && std::abs(bobEye[2]) < 1.0e-6f);

        auto bobFrontSec = wrapSec(10u, 0, {makeTitanLayer(LUCIORA_SOLID, 1u)});
        bobFrontSec.origin[2] = -2;
        bobFrontSec.min_xyz[1] = 0.125f;
        bobFrontSec.max_xyz[1] = 0.125f;

        auto bobBackSec = bobFrontSec;
        bobBackSec.section_id = 11u;
        bobBackSec.min_xyz[1] = 0.625f;
        bobBackSec.max_xyz[1] = 0.625f;

        // Without bobbing (projection[13] == 0), +Y plane at y = 0.125 is above raw eye y = 0 and excluded;
        // with bobbing (projection[13] == -0.40 -> eye.y = +0.40), y = 0.125 is kept while y = 0.625 is excluded.
        auto perspNoBob = perspBob;
        perspNoBob.projection[13] = 0.0f;
        CHECK((VisibleScene::Mask(bobFrontSec, perspNoBob) & (1u << 2u)) == 0u);
        CHECK((VisibleScene::Mask(bobFrontSec, perspBob) & (1u << 2u)) != 0u);
        CHECK((VisibleScene::Mask(bobBackSec, perspBob) & (1u << 2u)) == 0u);

        const luciora_terrain_section_desc bobPair[]{bobFrontSec, bobBackSec};
        const uint32_t bobVisIds[]{10u, 11u};
        VisibleScene bobSceneTest;
        CHECK(bobSceneTest.Apply(300u, perspBob, {}, bobPair, bobVisIds));
        CHECK(bobSceneTest.Layers().size() == 2u);
        CHECK((bobSceneTest.Layers()[0].Mask & (1u << 2u)) != 0u);
        CHECK((bobSceneTest.Layers()[1].Mask & (1u << 2u)) == 0u);

        // Orthographic / non-perspective view (rv has identity projection -> ComputeBackfaceEyeOffset == false)
        // conservatively preserves all direction buckets (0x7Fu) on TITAN_CLUSTER_SOA layers.
        float orthoEye[3]{};
        CHECK(!ComputeBackfaceEyeOffset(rv, orthoEye));
        CHECK(bobSceneTest.Apply(300u, rv, {}, {}, bobVisIds));
        CHECK(bobSceneTest.Layers()[0].Mask == 0x7Fu);
        CHECK(bobSceneTest.Layers()[1].Mask == 0x7Fu);
    }

    // CP-05: Bounded ring DirtySectionJournal (capacity 16384), multi-generation replay & deduplication,
    // atomic rejection preservation, exact boundary fill, partial-gen eviction stripping, single-gen
    // overflow, ABA epoch reuse via EpochSerial, and cross-instance SceneId isolation.
    {
        VisibleScene js;
        luciora_world_view_desc jv{};
        jv.struct_size = sizeof(jv);
        for (int i = 0; i < 16; i += 5) {
            jv.projection[i] = jv.view_rotation[i] = jv.inv_view_rotation[i] = 1.0f;
        }
        auto makeJournalSec = [](uint32_t id, int32_t ox, int32_t oy, int32_t oz,
                                 float minX = 0.0f, float maxX = 16.0f) {
            luciora_terrain_section_desc s{};
            s.struct_size = sizeof(s);
            s.section_id = id;
            s.origin[0] = ox;
            s.origin[1] = oy;
            s.origin[2] = oz;
            s.min_xyz[0] = minX;
            s.min_xyz[1] = 0.0f;
            s.min_xyz[2] = 0.0f;
            s.max_xyz[0] = maxX;
            s.max_xyz[1] = 16.0f;
            s.max_xyz[2] = 16.0f;
            s.layer_count = 1u;
            auto& l = s.layers[0];
            l.struct_size = sizeof(l);
            l.heap_resource_id = 10u;
            l.layer = LUCIORA_SOLID;
            l.format = LUCIORA_TERRAIN_VANILLA_PACKED;
            l.face_count = 1u;
            l.index_count = 6u;
            l.byte_offset = 0u;
            l.byte_size = 160u;
            l.face_texel_offset = 0u;
            l.baked_texel_offset = 2u;
            l.buckets[6] = {0u, 1u};
            return s;
        };

        std::pmr::vector<DirtySectionBox> queried;
        // 1. Uninitialized scene must always return OverflowMustRebuild and clear pre-populated output.
        queried.push_back(DirtySectionBox{{1, 2, 3}, kDirtySectionUpdated});
        CHECK(js.QueryDirtyJournal(DirtyJournalCursor{}, queried) == JournalStatus::OverflowMustRebuild);
        CHECK(queried.empty());
        CHECK(js.EpochSerial() == 0u && js.DirtyJournalSize() == 0u && !js.DirtyJournalOverflowed());

        // 2. Initial Apply establishes epoch 400, serial 1, gen 0.
        const auto sA = makeJournalSec(1u, 0, 0, 0, -1.0f, 16.0f);
        const auto sB = makeJournalSec(2u, 16, 0, 0, 0.0f, 16.0f);
        const luciora_terrain_section_desc initAB[]{sA, sB};
        CHECK(js.Apply(400u, jv, {}, initAB, {}));
        CHECK(js.EpochSerial() == 1u && js.DirtyGeneration() == 0u && js.DirtyJournalSize() == 0u);
        CHECK(js.OldestJournalGeneration() == 0u && js.MinResumableDirtyGeneration() == 0u);
        const auto cur0 = js.CurrentDirtyCursor();
        CHECK(js.QueryDirtyJournal(cur0, queried) == JournalStatus::UpToDate && queried.empty());

        // Future cursor generation or wrong epoch/serial/sceneId returns OverflowMustRebuild.
        auto badCur = cur0;
        badCur.DirtyGeneration = 1u;
        CHECK(js.QueryDirtyJournal(badCur, queried) == JournalStatus::OverflowMustRebuild);
        badCur = cur0;
        badCur.Epoch = 399u;
        CHECK(js.QueryDirtyJournal(badCur, queried) == JournalStatus::OverflowMustRebuild);
        badCur = cur0;
        badCur.EpochSerial = 2u;
        CHECK(js.QueryDirtyJournal(badCur, queried) == JournalStatus::OverflowMustRebuild);

        // 3. Multi-generation replay across empty deltas + overlapping origin min/max & flag merge.
        const auto sA2 = makeJournalSec(1u, 0, 0, 0, -3.0f, 18.0f);
        CHECK(js.Apply(400u, jv, {}, {&sA2, 1u}, {}));  // gen 1: origin (0,0,0) Removed|Updated, X in [-3, 18]
        const auto cur1 = js.CurrentDirtyCursor();
        CHECK(cur1.DirtyGeneration == 1u && js.DirtyJournalSize() == 1u && js.OldestJournalGeneration() == 1u);

        const auto sA3 = makeJournalSec(1u, 0, 0, 0, 0.0f, 22.0f);
        const auto sC = makeJournalSec(3u, -16, 0, 0, -2.0f, 16.0f);
        const luciora_terrain_section_desc gen2Updates[]{sA3, sC};
        CHECK(js.Apply(400u, jv, {}, gen2Updates, {}));  // gen 2: origins (-16,0,0) and (0,0,0)
        const auto cur2 = js.CurrentDirtyCursor();
        CHECK(cur2.DirtyGeneration == 2u && js.DirtyJournalSize() == 3u);

        // Empty delta clears DirtySections() while journal preserves all prior generations.
        CHECK(js.Apply(400u, jv, {}, {}, {}));
        CHECK(js.DirtySections().empty() && js.DirtyGeneration() == 2u);

        // Remove section B at gen 3, followed by another empty delta.
        const uint32_t remB[]{2u};
        CHECK(js.Apply(400u, jv, remB, {}, {}));
        const auto cur3 = js.CurrentDirtyCursor();
        CHECK(cur3.DirtyGeneration == 3u && js.DirtyJournalSize() == 4u);
        CHECK(js.Apply(400u, jv, {}, {}, {}));
        CHECK(js.DirtySections().empty());

        // Atomic rejection must not mutate journal or generation.
        const uint32_t badVis[]{999u};
        CHECK(!js.Apply(400u, jv, {}, {&sB, 1u}, badVis));
        CHECK(js.DirtyGeneration() == 3u && js.DirtyJournalSize() == 4u && js.EpochSerial() == 1u);

        // Replay (0, 3]: merged union across gen 1 + gen 2 + gen 3 -> (-16,0,0), (0,0,0), (16,0,0).
        CHECK(js.QueryDirtyJournal(cur0, queried) == JournalStatus::HasDelta);
        CHECK(queried.size() == 3u);
        CHECK(queried[0].Origin[0] == -16 && queried[0].Flags == kDirtySectionUpdated && queried[0].MinLocal[0] == -2.0f);
        CHECK(queried[1].Origin[0] == 0 && queried[1].Flags == (kDirtySectionRemoved | kDirtySectionUpdated) &&
              queried[1].MinLocal[0] == -3.0f && queried[1].MaxLocal[0] == 22.0f);
        CHECK(queried[2].Origin[0] == 16 && queried[2].Flags == kDirtySectionRemoved);

        // Replay (1, 3]: gen 2 + gen 3 only.
        CHECK(js.QueryDirtyJournal(cur1, queried) == JournalStatus::HasDelta);
        CHECK(queried.size() == 3u);
        CHECK(queried[1].Origin[0] == 0 && queried[1].MinLocal[0] == -3.0f && queried[1].MaxLocal[0] == 22.0f);

        // Replay (2, 3]: gen 3 only (origin 16 removed).
        CHECK(js.QueryDirtyJournal(cur2, queried) == JournalStatus::HasDelta);
        CHECK(queried.size() == 1u && queried[0].Origin[0] == 16 && queried[0].Flags == kDirtySectionRemoved);
        CHECK(js.QueryDirtyJournal(cur3, queried) == JournalStatus::UpToDate && queried.empty());

        // 4. Exact capacity fill (64 generations x 256 unique origins = 16,384) -> ZERO overflow.
        CHECK(js.Apply(401u, jv, {}, {&sA, 1u}, {}));
        const auto capCur0 = js.CurrentDirtyCursor();
        CHECK(capCur0.EpochSerial == 2u && capCur0.DirtyGeneration == 0u);
        constexpr uint32_t kBatchSize = 256u;
        constexpr uint32_t kFullBatches = static_cast<uint32_t>(VisibleScene::kDirtyJournalCapacity / kBatchSize);
        static_assert(kFullBatches * kBatchSize == VisibleScene::kDirtyJournalCapacity);
        std::vector<luciora_terrain_section_desc> batchSecs;
        batchSecs.reserve(kBatchSize);
        DirtyJournalCursor capCur1{};
        for (uint32_t g = 0u; g < kFullBatches; ++g) {
            batchSecs.clear();
            for (uint32_t i = 0u; i < kBatchSize; ++i) {
                const uint32_t secId = 10u + g * kBatchSize + i;
                batchSecs.push_back(makeJournalSec(secId, static_cast<int32_t>(i) * 16, static_cast<int32_t>(g) * 16, 0));
            }
            CHECK(js.Apply(401u, jv, {}, batchSecs, {}));
            if (g == 0u) capCur1 = js.CurrentDirtyCursor();
        }
        CHECK(js.DirtyJournalSize() == VisibleScene::kDirtyJournalCapacity);
        CHECK(!js.DirtyJournalOverflowed());
        CHECK(js.OldestJournalGeneration() == 1u && js.MinResumableDirtyGeneration() == 0u);
        CHECK(js.QueryDirtyJournal(capCur0, queried) == JournalStatus::HasDelta);
        CHECK(queried.size() == VisibleScene::kDirtyJournalCapacity);

        // 5. Eviction & partial-generation stripping: 1 more box evicts 1 entry of gen 1 and strips all 256 entries of gen 1.
        const auto sOverflowOne = makeJournalSec(50000u, -1024, 0, -1024);
        CHECK(js.Apply(401u, jv, {}, {&sOverflowOne, 1u}, {}));
        CHECK(js.DirtyJournalOverflowed());
        CHECK(js.OldestJournalGeneration() == 2u && js.MinResumableDirtyGeneration() == 1u);
        CHECK(js.DirtyJournalSize() == VisibleScene::kDirtyJournalCapacity - kBatchSize + 1u);
        CHECK(js.QueryDirtyJournal(capCur0, queried) == JournalStatus::OverflowMustRebuild && queried.empty());
        CHECK(js.QueryDirtyJournal(capCur1, queried) == JournalStatus::HasDelta);
        CHECK(queried.size() == VisibleScene::kDirtyJournalCapacity - kBatchSize + 1u);

        // 6. Single-generation burst > kDirtyJournalCapacity (16,385 unique dirty boxes in one Apply).
        const auto preBurstCur = js.CurrentDirtyCursor();
        std::vector<luciora_terrain_section_desc> hugeBurst;
        hugeBurst.reserve(VisibleScene::kDirtyJournalCapacity + 1u);
        for (uint32_t i = 0u; i <= VisibleScene::kDirtyJournalCapacity; ++i) {
            hugeBurst.push_back(makeJournalSec(
                100000u + i,
                static_cast<int32_t>(i & 255u) * 16,
                static_cast<int32_t>((i >> 8u) & 255u) * 16,
                160));
        }
        CHECK(js.Apply(401u, jv, {}, hugeBurst, {}));
        const auto postBurstCur = js.CurrentDirtyCursor();
        CHECK(js.DirtyJournalSize() == 0u && js.OldestJournalGeneration() == 0u);
        CHECK(js.MinResumableDirtyGeneration() == postBurstCur.DirtyGeneration);
        CHECK(js.QueryDirtyJournal(preBurstCur, queried) == JournalStatus::OverflowMustRebuild && queried.empty());
        CHECK(js.QueryDirtyJournal(postBurstCur, queried) == JournalStatus::UpToDate && queried.empty());

        // Subsequent normal update after a huge burst recovers incrementally for consumers at postBurstCur.
        const auto sAfterBurst = makeJournalSec(200000u, 32, 64, 96);
        CHECK(js.Apply(401u, jv, {}, {&sAfterBurst, 1u}, {}));
        CHECK(js.DirtyJournalSize() == 1u && js.OldestJournalGeneration() == postBurstCur.DirtyGeneration + 1u);
        CHECK(js.QueryDirtyJournal(preBurstCur, queried) == JournalStatus::OverflowMustRebuild);
        CHECK(js.QueryDirtyJournal(postBurstCur, queried) == JournalStatus::HasDelta);
        CHECK(queried.size() == 1u && queried[0].Origin[0] == 32 && queried[0].Origin[1] == 64 && queried[0].Origin[2] == 96);

        // 7. ABA epoch reuse (400 -> 401 -> 400 + empty delta so EpochChanged() == false) caught via EpochSerial.
        CHECK(js.Apply(400u, jv, {}, {&sA, 1u}, {}));
        CHECK(js.EpochChanged() && js.EpochSerial() == 3u);
        CHECK(js.Apply(400u, jv, {}, {}, {}));
        CHECK(!js.EpochChanged() && js.Epoch() == 400u && js.EpochSerial() == 3u);
        CHECK(js.QueryDirtyJournal(cur0, queried) == JournalStatus::OverflowMustRebuild && queried.empty());

        // 8. Cross-instance SceneId isolation (separate VisibleScene with identical epoch/serial/gen)
        //    and compile-time enforcement against implicit copy/move aliasing.
        static_assert(!std::is_copy_constructible_v<VisibleScene>);
        static_assert(!std::is_copy_assignable_v<VisibleScene>);
        static_assert(!std::is_move_constructible_v<VisibleScene>);
        static_assert(!std::is_move_assignable_v<VisibleScene>);
        VisibleScene jsOther;
        CHECK(jsOther.Apply(400u, jv, {}, {&sA, 1u}, {}));
        CHECK(jsOther.Epoch() == 400u && jsOther.EpochSerial() == 1u && jsOther.DirtyGeneration() == 0u);
        CHECK(jsOther.QueryDirtyJournal(cur0, queried) == JournalStatus::OverflowMustRebuild && queried.empty());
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
