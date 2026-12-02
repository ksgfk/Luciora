#pragma once

#include <radray/gpu/types.h>
#include <raynium/bridge.h>

namespace raynium {
void QueryDeviceInfo(radray::gpu::Device& device, radray::gpu::CommandQueue& queue, rn_device_info& info);
}
