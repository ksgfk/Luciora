#pragma once

#include <luciora/shader_codegen.h>
#include <radray/gpu_impl/backend/vulkan_helper.h>
#include <cstdint>

namespace luciora::detail {

void ConfigureWaveOps(lc::dxil::DxilTarget& target, bool supported, uint32_t minimum, uint32_t maximum) noexcept;
[[nodiscard]] const char* VulkanRasterLimitError(const VkPhysicalDeviceLimits& limits, const lc::raster::Interface& io) noexcept;

}  // namespace luciora::detail
