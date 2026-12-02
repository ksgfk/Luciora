#pragma once

#include <radray/gpu/types.h>
#include <raynium/bridge.h>

namespace radray {
class DeviceContext;
}

struct rn_runtime {
    struct {
        radray::unique_ptr<radray::DeviceContext> Context;
        // Both references are borrowed from Context for its entire lifetime.
        radray::gpu::Device& Device;
        radray::gpu::CommandQueue& Queue;
    } Runtime;
    rn_renderer* Renderer{};
    rn_device_info Info{};
};
