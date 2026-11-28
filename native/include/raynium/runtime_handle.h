#pragma once

#include <radray/runtime/gpu_device.h>
#include <raynium/bridge.h>

struct rn_runtime {
    radray::unique_ptr<radray::DeviceContext> Runtime;
    rn_renderer* Renderer{};
    rn_device_info Info{};
};
