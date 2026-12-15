#include "test_luciora_abi.h"

namespace luciora::tests {

void LucioraAbi::ExpectRejectedDescriptor() const {
    lc_runtime* runtime = nullptr;
    EXPECT_EQ(lc_create_runtime(&_desc, &runtime), LC_STATUS_FAILED);
    EXPECT_EQ(runtime, nullptr);
    lc_destroy_runtime(runtime);
}

TEST_F(LucioraAbi, ReportsFixedRecordSizes) {
    lc_abi_info info{};
    info.abi_info_size = sizeof(info);
    EXPECT_EQ(lc_get_abi_version(), 1u);
    ASSERT_EQ(lc_query_abi(&info), LC_STATUS_OK);
    EXPECT_EQ(info.abi_version, LC_ABI_VERSION);
    EXPECT_EQ(info.abi_info_size, 16u);
    EXPECT_EQ(info.runtime_desc_size, sizeof(lc_runtime_desc));
    EXPECT_EQ(info.device_info_size, sizeof(lc_device_info));
}

TEST_F(LucioraAbi, RejectsInvalidQueriesWithoutWriting) {
    lc_abi_info info{};
    EXPECT_EQ(lc_query_abi(nullptr), LC_STATUS_FAILED);
    EXPECT_EQ(lc_query_abi(&info), LC_STATUS_FAILED);
    EXPECT_EQ(info.abi_version, 0u);
    info.abi_info_size = sizeof(info) + 4;
    EXPECT_EQ(lc_query_abi(&info), LC_STATUS_FAILED);
    EXPECT_EQ(info.abi_info_size, sizeof(info) + 4);
    lc_device_info device{};
    device.struct_size = sizeof(device);
    EXPECT_EQ(lc_query_device_info(nullptr, &device), LC_STATUS_FAILED);
    lc_destroy_runtime(nullptr);
}

TEST_F(LucioraAbi, ClearsOutputOnMissingDescriptor) {
    auto* runtime = reinterpret_cast<lc_runtime*>(&_desc);
    EXPECT_EQ(lc_create_runtime(&_desc, nullptr), LC_STATUS_FAILED);
    EXPECT_EQ(lc_create_runtime(nullptr, &runtime), LC_STATUS_FAILED);
    EXPECT_EQ(runtime, nullptr);
}

TEST_F(LucioraAbi, RejectsWrongDescriptorSize) {
    _desc.struct_size--;
    ExpectRejectedDescriptor();
}

TEST_F(LucioraAbi, RejectsUnknownFlags) {
    _desc.flags = 2u;
    ExpectRejectedDescriptor();
}

TEST_F(LucioraAbi, RejectsUnknownBackend) {
    _desc.backend = static_cast<lc_backend>(0);
    ExpectRejectedDescriptor();
}

}  // namespace luciora::tests
