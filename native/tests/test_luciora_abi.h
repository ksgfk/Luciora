#pragma once

#include <luciora/bridge.h>
#include <gtest/gtest.h>

namespace luciora::tests {

class LucioraAbi : public testing::Test {
protected:
    void ExpectRejectedDescriptor() const;

    lc_runtime_desc _desc{sizeof(lc_runtime_desc), LC_BACKEND_VULKAN, 0};
};

}  // namespace luciora::tests
