#include <luciora/runtime.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <memory>
#include <string_view>
#include <vector>
#include <radray/gpu/low_latency.h>
#include <radray/gpu_impl/factory.h>
#include <radray/profiler.h>
#ifdef _WIN32
#include <luciora/pcl_stats.h>
#endif

namespace gpu = radray::gpu;
static_assert(sizeof(luciora_vulkan_borrow_desc) == 128 && offsetof(luciora_vulkan_borrow_desc, Features) == 80);
static_assert(sizeof(luciora_vulkan_queue_desc) == 24 && sizeof(luciora_latency_timing_sample) == 112);
static_assert(sizeof(gpu::LatencyTimingSample) == sizeof(luciora_latency_timing_sample));

struct luciora_runtime {
    radray::ScopedProfiler Profiler;
    bool Borrowed{};
    radray::shared_ptr<gpu::Device> Device;
    gpu::LowLatencyExtension* Latency{};
#ifdef _WIN32
    std::unique_ptr<luciora::PclStats> Stats;
#endif
    ~luciora_runtime() {
#ifdef _WIN32
        Stats.reset();
#endif
        Device.reset();
        if (Borrowed) gpu::ShutdownVulkanEnv();
    }
};

namespace {
constexpr uint32_t kValidBorrowFlags =
    LUCIORA_VULKAN_BORROW_VULKAN_VALIDATION | LUCIORA_VULKAN_BORROW_RHI_VALIDATION | LUCIORA_VULKAN_BORROW_PCL_STATS;

bool extensions(const char* const* names, uint32_t count, std::vector<std::string_view>& out) {
    if (count > 4096 || (count && !names)) return false;
    for (uint32_t i = 0; i < count; ++i) {
        if (!names[i] || !*names[i]) return false;
        out.emplace_back(names[i]);
    }
    return true;
}

int32_t check(const luciora_runtime* runtime, uint64_t chain) noexcept {
    if (!runtime || !chain) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    if (runtime->Device->IsDeviceLost()) return LUCIORA_RUNTIME_DEVICE_LOST;
    return runtime->Latency ? LUCIORA_RUNTIME_OK : LUCIORA_RUNTIME_UNSUPPORTED;
}
}  // namespace

int32_t luciora_runtime_create_borrowed_vulkan(const luciora_vulkan_borrow_desc* desc, luciora_runtime** out_runtime) {
    if (!out_runtime) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    *out_runtime = nullptr;
    if (!desc || desc->StructSize != sizeof(*desc) || desc->AbiVersion != 1 || !desc->Instance || !desc->GetInstanceProcAddr ||
        !desc->PhysicalDevice || !desc->Device || !desc->Queues || !desc->QueueCount || desc->QueueCount > 256 || (desc->Flags & ~kValidBorrowFlags)) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    try {
        std::vector<std::string_view> instanceNames, deviceNames;
        if (!extensions(desc->InstanceExtensions, desc->InstanceExtensionCount, instanceNames) || !extensions(desc->DeviceExtensions, desc->DeviceExtensionCount, deviceNames)) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
        std::vector<gpu::VulkanBorrowedQueueDescriptor> queues;
        for (uint32_t i = 0; i < desc->QueueCount; ++i) {
            const auto& q = desc->Queues[i];
            if (!q.Queue || q.Type >= 3 || q.Reserved) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
            queues.push_back({static_cast<gpu::QueueType>(q.Type), q.Queue, q.FamilyIndex, q.QueueIndex});
        }
        const auto& f = desc->Features;
        if (!f.TimelineSemaphore) return LUCIORA_RUNTIME_UNSUPPORTED;
        const gpu::VulkanBorrowedDeviceFeatures features{
            f.TimelineSemaphore != 0, f.PresentId != 0, f.PresentId2 != 0, f.MultiDrawIndirect != 0, f.DrawIndirectFirstInstance != 0,
            f.SamplerAnisotropy != 0, f.FillModeNonSolid != 0, f.ShaderDrawParameters != 0, f.HostQueryReset != 0, f.Synchronization2 != 0,
            f.VertexAttributeInstanceRateDivisor != 0, f.MultiDraw != 0};
        auto ctx = std::make_unique<luciora_runtime>();
        if (!gpu::BorrowVulkanEnv({desc->Instance, desc->GetInstanceProcAddr, instanceNames, (desc->Flags & LUCIORA_VULKAN_BORROW_VULKAN_VALIDATION) != 0})) return LUCIORA_RUNTIME_ERROR;
        ctx->Borrowed = true;
        ctx->Device = gpu::CreateDevice(gpu::VulkanBorrowedDeviceDescriptor{desc->PhysicalDevice, desc->Device, queues, deviceNames, features},
                                        {.IsEnabled = (desc->Flags & LUCIORA_VULKAN_BORROW_RHI_VALIDATION) != 0})
                          .Release();
        if (!ctx->Device) return LUCIORA_RUNTIME_ERROR;
        ctx->Latency = ctx->Device->GetExtension<gpu::LowLatencyExtension>().Get();
#ifdef _WIN32
        if (ctx->Latency && (desc->Flags & LUCIORA_VULKAN_BORROW_PCL_STATS)) {
            ctx->Stats = std::make_unique<luciora::PclStats>();
            ctx->Stats->start();
        }
#endif
        *out_runtime = ctx.release();
        return LUCIORA_RUNTIME_OK;
    } catch (...) {
        return LUCIORA_RUNTIME_ERROR;
    }
}

void luciora_runtime_destroy(luciora_runtime* runtime) { delete runtime; }

uint32_t luciora_runtime_has_low_latency(const luciora_runtime* runtime) {
    return runtime && runtime->Latency && !runtime->Device->IsDeviceLost();
}

int32_t luciora_runtime_set_sleep_mode(luciora_runtime* runtime, uint64_t swapchain, uint32_t enabled, uint32_t boost, uint32_t interval_us) {
    if (boost > enabled || enabled > 1 || (!enabled && interval_us)) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    if (const auto status = check(runtime, swapchain)) return status;
    if (runtime->Latency->SetSleepMode(gpu::NativeLatencySwapChain{swapchain}, {enabled != 0, boost != 0, interval_us})) return LUCIORA_RUNTIME_OK;
    return runtime->Device->IsDeviceLost() ? LUCIORA_RUNTIME_DEVICE_LOST : LUCIORA_RUNTIME_ERROR;
}

int32_t luciora_runtime_sleep(luciora_runtime* runtime, uint64_t swapchain, uint64_t timeout_ns) {
    if (const auto status = check(runtime, swapchain)) return status;
    using Code = gpu::SwapChainResultCode;
    switch (runtime->Latency->Sleep(gpu::NativeLatencySwapChain{swapchain}, timeout_ns)) {
        case Code::Ok: return LUCIORA_RUNTIME_OK;
        case Code::NotReady: return LUCIORA_RUNTIME_TIMEOUT;
        case Code::DeviceLost: return LUCIORA_RUNTIME_DEVICE_LOST;
        case Code::Unsupported: return LUCIORA_RUNTIME_UNSUPPORTED;
        case Code::InvalidArgument: return LUCIORA_RUNTIME_INVALID_ARGUMENT;
        default: return LUCIORA_RUNTIME_ERROR;
    }
}

int32_t luciora_runtime_set_latency_marker(luciora_runtime* runtime, uint64_t swapchain, uint64_t frame_id, uint32_t marker) {
    if (!frame_id || marker > LUCIORA_TRIGGER_FLASH) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    if (const auto status = check(runtime, swapchain)) return status;
    runtime->Latency->SetMarker(gpu::NativeLatencySwapChain{swapchain}, frame_id, static_cast<gpu::LatencyMarker>(marker));
#ifdef _WIN32
    if (runtime->Stats) runtime->Stats->mark(frame_id, marker);
#endif
    return LUCIORA_RUNTIME_OK;
}

int32_t luciora_runtime_get_latency_timings(luciora_runtime* runtime, uint64_t swapchain, luciora_latency_timing_sample* samples, uint32_t capacity, uint32_t* out_count) {
    if (!out_count) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    *out_count = 0;
    if (capacity && !samples) return LUCIORA_RUNTIME_INVALID_ARGUMENT;
    if (const auto status = check(runtime, swapchain)) return status;
    std::array<gpu::LatencyTimingSample, 64> buffer;
    const auto count = runtime->Latency->GetTimings(gpu::NativeLatencySwapChain{swapchain}, std::span{buffer}.first(std::min<size_t>(capacity, buffer.size())));
    for (size_t i = 0; i < count; ++i) samples[i] = std::bit_cast<luciora_latency_timing_sample>(buffer[i]);
    *out_count = static_cast<uint32_t>(count);
    return LUCIORA_RUNTIME_OK;
}
