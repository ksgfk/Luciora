#pragma once

#include <radray/gpu/types.h>
#include <luciora/bridge.h>

namespace radray {
class DeviceContext;
}

struct lc_runtime {
    struct {
        radray::unique_ptr<radray::DeviceContext> Context;
        // Both references are borrowed from Context for its entire lifetime.
        radray::gpu::Device& Device;
        radray::gpu::CommandQueue& Queue;
    } Runtime;
    lc_renderer* Renderer{};
    lc_device_info Info{};
};
