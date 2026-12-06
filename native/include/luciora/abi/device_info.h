#pragma once

#include <radray/gpu/types.h>
#include <luciora/bridge.h>

namespace luciora {
void QueryDeviceInfo(radray::gpu::Device& device, radray::gpu::CommandQueue& queue, lc_device_info& info);
}
