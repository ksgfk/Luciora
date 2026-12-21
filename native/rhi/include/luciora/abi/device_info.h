#pragma once

#include <radray/gpu/types.h>
#include <luciora/gpu.h>

namespace luciora {
void QueryDeviceInfo(radray::gpu::Device& device, radray::gpu::CommandQueue& queue, luciora_gpu_device_info& info);
}
