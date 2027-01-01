#pragma once

#include "shader_binder.h"

#include <radray/gpu_impl/backend/vulkan_helper.h>
#include <algorithm>
#include <bit>

namespace luciora::detail {

// Intersect the driver's range with legal DXIL wave sizes. Some drivers omit one bound.
inline void ConfigureWaveOps(lc::dxil::DxilTarget& target, bool supported, uint32_t minimum, uint32_t maximum) noexcept {
    target.enable_wave_ops = false;
    target.wave_lane_count_min = target.wave_lane_count_max = 0;
    if (!supported || minimum > 128 || (maximum && maximum < 4)) return;
    const auto lower = minimum ? std::bit_ceil(std::max(minimum, 4u)) : 0u;
    const auto upper = std::bit_floor(std::min(maximum, 128u));
    if ((!lower && !upper) || (lower && upper && lower > upper)) return;
    target.wave_lane_count_min = lower ? lower : upper;
    target.wave_lane_count_max = upper ? upper : lower;
    target.enable_wave_ops = true;
}

[[nodiscard]] inline const char* VulkanRasterLimitError(const VkPhysicalDeviceLimits& limits, const lc::raster::Interface& io) noexcept {
    if (!limits.maxViewports || limits.maxPushConstantsSize < sizeof(DrawConstants) || limits.maxVertexOutputComponents < 4)
        return "Insufficient Vulkan raster limits.";
    // Reserve gl_Position; each LC varying occupies a separate location, even for scalar fields.
    const auto components = std::min(limits.maxVertexOutputComponents - 4u, limits.maxFragmentInputComponents);
    if (io.varying_components > components || io.varying_locations > components / 4) return "Varyings exceed Vulkan stage interface limits.";
    if (io.color_count > limits.maxFragmentOutputAttachments || uint64_t{io.fragment_storage_resources} + io.color_count > limits.maxFragmentCombinedOutputResources)
        return "Fragment outputs exceed Vulkan resource limits.";
    return nullptr;
}

}  // namespace luciora::detail
