#include <gtest/gtest.h>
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
}  // namespace luciora
