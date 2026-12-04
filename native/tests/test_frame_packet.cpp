#include <gtest/gtest.h>
#include <raynium/session/batch_envelope.h>

namespace raynium {
TEST(FramePacket, BorrowedTablesStayInPlaceAndCopiedPacketsOwnTheirBytes) {
    const uint64_t id = 42;
    rn_terrain_view_desc view{};
    view.struct_size = sizeof(view);
    rn_batch_desc desc{};
    desc.struct_size = sizeof(desc);
    desc.views = &view;
    desc.view_count = 1;
    desc.captures = &id;
    desc.capture_count = 1;
    desc.commands = &id;
    desc.command_bytes = sizeof(id);
    BatchEnvelope envelope;
    desc.flags = RN_BATCH_BORROW_POOLED;
    ASSERT_TRUE(envelope.Freeze(desc));
    EXPECT_EQ(envelope.Batch.views, &view);
    EXPECT_EQ(envelope.Batch.captures, &id);
    EXPECT_EQ(envelope.Batch.commands, &id);
    envelope.Reset();
    desc.flags = 0;
    ASSERT_TRUE(envelope.Freeze(desc));
    EXPECT_NE(envelope.Batch.views, &view);
    EXPECT_NE(envelope.Batch.captures, &id);
    EXPECT_NE(envelope.Batch.commands, &id);
    EXPECT_EQ(*envelope.Batch.captures, id);
}
}  // namespace raynium
