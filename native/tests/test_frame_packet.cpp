#include <gtest/gtest.h>
#include <radray/types.h>
#include <luciora/abi/resource_handles.h>
#include <luciora/session/batch_envelope.h>

namespace luciora {
TEST(FramePacket, BorrowedTablesStayInPlaceAndCopiedPacketsOwnTheirBytes) {
    const uint64_t id = 42;
    lc_terrain_view_desc view{};
    view.struct_size = sizeof(view);
    lc_batch_desc desc{};
    desc.struct_size = sizeof(desc);
    desc.views = &view;
    desc.view_count = 1;
    lc_timestamp_write query{};
    desc.queries = &query;
    desc.query_count = 1;
    desc.commands = &id;
    desc.command_bytes = sizeof(id);
    BatchEnvelope envelope;
    desc.flags = LC_BATCH_BORROW_POOLED;
    ASSERT_TRUE(envelope.Freeze(desc));
    EXPECT_EQ(envelope.Batch.views, &view);
    EXPECT_EQ(envelope.Batch.queries, &query);
    EXPECT_EQ(envelope.Batch.commands, &id);
    envelope.Reset();
    desc.flags = 0;
    ASSERT_TRUE(envelope.Freeze(desc));
    EXPECT_NE(envelope.Batch.views, &view);
    EXPECT_NE(envelope.Batch.queries, &query);
    EXPECT_NE(envelope.Batch.commands, &id);
    EXPECT_EQ(*static_cast<const uint64_t*>(envelope.Batch.commands), id);
}

TEST(FramePacket, FreezesNearFieldAndValidatesBeamExtent) {
    auto field = radray::make_unique<lc_world_volume>();
    auto& last = field->sections[342];
    last.media[63] = 0x82030405u;
    last.opaque[127] = 0x80000000u;
    lc_texture color{}, depth{};
    lc_world_light beam{};
    beam.radius = 5;
    beam.flags = LC_LIGHT_BEAM;
    lc_world_frame_desc frame{};
    frame.struct_size = sizeof(frame);
    frame.color.texture = &color;
    frame.depth.texture = &depth;
    frame.area = {0, 0, 16, 16};
    frame.flags = LC_WORLD_MAIN;
    frame.lights = &beam;
    frame.light_count = 1;
    field->boundaries[7].entity = -23;
    field->boundaries[7].water[23] = 0x800001u;
    frame.volume = field.get();
    lc_batch_desc desc{};
    desc.struct_size = sizeof(desc);
    desc.worlds = &frame;
    desc.world_count = 1;
    BatchEnvelope envelope;
    EXPECT_FALSE(envelope.Freeze(desc));
    envelope.Reset();
    beam.phase = 4;
    for (const auto flags : {LC_LIGHT_DISK_MASK | LC_LIGHT_LAVA, LC_LIGHT_DISK_POS_X | LC_LIGHT_BEAM}) {
        beam.flags = uint32_t(flags);
        EXPECT_FALSE(envelope.Freeze(desc));
        envelope.Reset();
    }
    constexpr uint32_t kBurner = LC_LIGHT_DISK_NEG_Z | LC_LIGHT_FLAME;
    for (const auto flags : {kBurner | (1u << 28), (1u << 12) | LC_LIGHT_DISK_POS_X, (1u << 12) | LC_LIGHT_FLAME}) {
        beam.flags = flags;
        EXPECT_FALSE(envelope.Freeze(desc));
        envelope.Reset();
    }
    for (const auto flags : {kBurner, kBurner | (65535u << 12)}) {
        beam.flags = flags;
        ASSERT_TRUE(envelope.Freeze(desc));
        EXPECT_EQ(envelope.Batch.worlds[0].lights[0].flags, beam.flags);
        envelope.Reset();
    }
    constexpr uint32_t kOriented = LC_LIGHT_BEAM | LC_LIGHT_ORIENTED;
    for (const auto flags : {uint32_t(LC_LIGHT_ORIENTED), 1u << 12, (1u << 31) | LC_LIGHT_BEAM,
                             (512u << 12) | kOriented, (512u << 22) | kOriented, kOriented | LC_LIGHT_FLAME}) {
        beam.flags = flags;
        EXPECT_FALSE(envelope.Freeze(desc));
        envelope.Reset();
    }
    beam.flags = kOriented | (511u << 12) | (513u << 22);
    ASSERT_TRUE(envelope.Freeze(desc));
    EXPECT_EQ(envelope.Batch.worlds[0].lights[0].flags, beam.flags);
    envelope.Reset();
    beam.flags = LC_LIGHT_BLACKBODY | LC_LIGHT_FLAME;
    for (const uint32_t invalid : {0u, 999u, 4001u, 0xffffffu}) {
        beam.tint = invalid;
        EXPECT_FALSE(envelope.Freeze(desc));
        envelope.Reset();
    }
    for (const uint32_t valid : {1000u, 2050u, 4000u}) {
        beam.tint = valid;
        ASSERT_TRUE(envelope.Freeze(desc));
        EXPECT_EQ(envelope.Batch.worlds[0].lights[0].tint, valid);
        envelope.Reset();
    }
    beam.flags = LC_LIGHT_LAVA | LC_LIGHT_DISK_NEG_Z;
    beam.phase = beam.radius;
    EXPECT_FALSE(envelope.Freeze(desc));
    envelope.Reset();
    beam.phase = 2;
    ASSERT_TRUE(envelope.Freeze(desc));
    EXPECT_EQ(envelope.Batch.worlds[0].lights[0].flags, beam.flags);
    envelope.Reset();
    beam.phase = 4;
    beam.flags = LC_LIGHT_BEAM;
    field->water_count = 1;
    EXPECT_FALSE(envelope.Freeze(desc));
    envelope.Reset();
    lc_water_section water{};
    frame.water_sections = &water;
    field->water_index[342] = 2;
    EXPECT_FALSE(envelope.Freeze(desc));
    envelope.Reset();
    field->water_index[342] = 1;
    water.levels[511] = 0x87000000u;
    water.optics[63] = 0x22446688u;
    water.exposure[63] = 0x30000000u;
    radray::array<uint32_t, 259> detail{};
    field->detail_words = uint32_t(detail.size());
    field->detail_offset[342] = (sizeof(lc_world_volume) + sizeof(water)) / sizeof(uint32_t);
    EXPECT_FALSE(envelope.Freeze(desc));
    envelope.Reset();
    frame.volume_detail = detail.data();
    detail[255] = (256u << 16) | (1u << 15);
    detail[256] = 257;
    detail[257] = 0x02ff8020u;
    detail[258] = 0xbfff8000u;
    EXPECT_FALSE(envelope.Freeze(desc));  // Second box truncated.
    envelope.Reset();
    detail[257] = 0x01ff8020u;
    ++field->detail_offset[342];
    EXPECT_FALSE(envelope.Freeze(desc));
    envelope.Reset();
    --field->detail_offset[342];
    field->reflection_mask = 1u << 27;
    EXPECT_FALSE(envelope.Freeze(desc));
    envelope.Reset();
    field->reflection_mask = 1u << 26;
    field->reflection_base = field->detail_offset[342] + field->detail_words;
    EXPECT_FALSE(envelope.Freeze(desc));
    envelope.Reset();
    radray::vector<uint32_t> reflected(detail.begin(), detail.end());
    reflected.resize(detail.size() + 4096, 0x8f102030u);
    field->detail_words = uint32_t(reflected.size());
    frame.volume_detail = reflected.data();
    --field->reflection_base;
    EXPECT_FALSE(envelope.Freeze(desc));
    envelope.Reset();
    ++field->reflection_base;
    // Optical palettes cannot point into a reflection or beyond the stream.
    water.optics_mode[0] = 3;
    water.optics[0] = field->reflection_base - 63;
    EXPECT_FALSE(envelope.Freeze(desc));
    envelope.Reset();
    water.optics_mode[0] = 2;
    water.optics[0] = field->detail_offset[342] - 1;
    EXPECT_FALSE(envelope.Freeze(desc));
    envelope.Reset();
    water.optics_mode[0] = 1;
    water.optics[0] = UINT32_MAX;
    EXPECT_FALSE(envelope.Freeze(desc));
    envelope.Reset();
    water.optics[0] = field->reflection_base - 4;
    ASSERT_TRUE(envelope.Freeze(desc));
    envelope.Reset();
    // A table follows the last reflected brick. Never accept partial
    // faces or mistake a material record for a geometry profile.
    reflected.resize(reflected.size() + 18, 0x00040010u);
    frame.volume_detail = reflected.data();
    field->detail_words = uint32_t(reflected.size()) - 1;
    EXPECT_FALSE(envelope.Freeze(desc));
    envelope.Reset();
    ++field->detail_words;
    field->detail_offset[0] = field->reflection_base;
    EXPECT_FALSE(envelope.Freeze(desc));
    envelope.Reset();
    field->detail_offset[0] = 0;
    field->bubble_count = 1;
    EXPECT_FALSE(envelope.Freeze(desc));  // Cannot alias the last palette word.
    envelope.Reset();
    reflected.insert(reflected.begin() + detail.size(), 0);
    frame.volume_detail = reflected.data();
    ++field->detail_words;
    ++field->reflection_base;
    constexpr auto kBubble = 111u | (111u << 7) | (111u << 14) | (1u << 21);
    for (const auto invalid : {0u, kBubble + 1, kBubble | (1u << 22), kBubble - 1}) {
        reflected[detail.size()] = invalid;
        EXPECT_FALSE(envelope.Freeze(desc));
        envelope.Reset();
    }
    reflected[detail.size()] = kBubble;
    ASSERT_TRUE(envelope.Freeze(desc));
    reflected[detail.size()] = 0;
    reflected.back() = reflected[detail.size() + 4095] = reflected[257] = 0;
    detail = {};
    water = {};
    last = {};
    field->boundaries[7] = {};
    beam.phase = 0;
    const auto& frozen = *envelope.Batch.worlds;
    ASSERT_NE(frozen.volume, nullptr);
    EXPECT_NE(frozen.volume, field.get());
    EXPECT_EQ(frozen.volume->boundaries[7].entity, -23);
    EXPECT_EQ(frozen.volume->boundaries[7].water[23], 0x800001u);
    EXPECT_EQ(frozen.volume->sections[342].media[63], 0x82030405u);
    EXPECT_EQ(frozen.volume->sections[342].opaque[127], 0x80000000u);
    ASSERT_NE(frozen.water_sections, nullptr);
    EXPECT_NE(frozen.water_sections, &water);
    EXPECT_EQ(frozen.volume->water_count, 1u);
    EXPECT_EQ(frozen.volume->water_index[342], 1u);
    EXPECT_EQ(frozen.water_sections[0].levels[511], 0x87000000u);
    EXPECT_EQ(frozen.water_sections[0].optics[63], 0x22446688u);
    EXPECT_EQ(frozen.water_sections[0].exposure[63], 0x30000000u);
    ASSERT_NE(frozen.volume_detail, nullptr);
    EXPECT_NE(frozen.volume_detail, reflected.data());
    EXPECT_EQ(frozen.volume->bubble_count, 1u);
    EXPECT_EQ(frozen.volume_detail[detail.size()], kBubble);
    EXPECT_EQ(frozen.volume_detail[detail.size() + 4095], 0x8f102030u);
    EXPECT_EQ(frozen.volume_detail[reflected.size() - 1], 0x00040010u);
    EXPECT_EQ(frozen.volume_detail[257], 0x01ff8020u);
    EXPECT_EQ(frozen.volume_detail[258], 0xbfff8000u);
    EXPECT_FLOAT_EQ(frozen.lights[0].phase, 4.f);
}
}  // namespace luciora
