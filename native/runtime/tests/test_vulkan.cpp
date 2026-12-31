#include <luciora/runtime.h>
#include <vulkan/vulkan.h>

#include <bit>
#include <cstdio>
#include <exception>
#include <vector>

namespace {
int exercise(VkInstance instance, VkPhysicalDevice gpu, uint32_t family) {
    float priority = 1;
    VkDeviceQueueCreateInfo queues{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, family, 1, &priority};
    VkPhysicalDeviceTimelineSemaphoreFeatures timeline{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES, nullptr, VK_TRUE};
    VkDeviceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    info.pNext = &timeline;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queues;
    VkDevice device{};
    if (vkCreateDevice(gpu, &info, nullptr, &device) != VK_SUCCESS) return 1;
    VkQueue queue{};
    vkGetDeviceQueue(device, family, 0, &queue);
    luciora_vulkan_queue_desc roles[]{{queue, 0, family, 0, 0}, {queue, 1, family, 0, 0}, {queue, 2, family, 0, 0}};
    luciora_vulkan_borrow_desc desc{};
    desc.StructSize = sizeof(desc);
    desc.AbiVersion = 1;
    desc.Instance = instance;
    desc.GetInstanceProcAddr = std::bit_cast<void*>(&vkGetInstanceProcAddr);
    desc.PhysicalDevice = gpu;
    desc.Device = device;
    desc.Queues = roles;
    desc.QueueCount = 3;
    desc.Features.TimelineSemaphore = 1;
    desc.Flags = LUCIORA_VULKAN_BORROW_RHI_VALIDATION;
    int error = 0;
    for (int pass = 0; pass < 2; ++pass) {
        luciora_runtime* runtime{};
        roles[0].FamilyIndex = UINT32_MAX;
        if (luciora_runtime_create_borrowed_vulkan(&desc, &runtime) != LUCIORA_RUNTIME_ERROR || runtime) error = 2;
        roles[0].FamilyIndex = family;
        if (luciora_runtime_create_borrowed_vulkan(&desc, &runtime) != LUCIORA_RUNTIME_OK || !runtime) error = 3;
        if (runtime) {
            luciora_runtime* duplicate{};
            if (luciora_runtime_create_borrowed_vulkan(&desc, &duplicate) == LUCIORA_RUNTIME_OK || duplicate) error = 4;
            uint32_t count = 42;
            if (luciora_runtime_has_low_latency(runtime) || luciora_runtime_get_latency_timings(runtime, 1, nullptr, 0, &count) != LUCIORA_RUNTIME_UNSUPPORTED || count) error = 5;
            luciora_runtime_destroy(runtime);
        }
        if (vkQueueWaitIdle(queue) != VK_SUCCESS) error = 6;
    }
    vkDestroyDevice(device, nullptr);
    return error;
}
}  // namespace

int main() try {
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = VK_API_VERSION_1_2;
    VkInstanceCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ci.pApplicationInfo = &app;
    VkInstance instance{};
    if (vkCreateInstance(&ci, nullptr, &instance) != VK_SUCCESS) return 77;
    uint32_t count = 0;
    int result = 77;
    if (vkEnumeratePhysicalDevices(instance, &count, nullptr) == VK_SUCCESS && count) {
        std::vector<VkPhysicalDevice> devices(count);
        if (vkEnumeratePhysicalDevices(instance, &count, devices.data()) != VK_SUCCESS)
            result = 7;
        else
            for (auto gpu : devices) {
                VkPhysicalDeviceProperties props{};
                vkGetPhysicalDeviceProperties(gpu, &props);
                if (props.apiVersion < VK_API_VERSION_1_2) continue;
                VkPhysicalDeviceTimelineSemaphoreFeatures timeline{};
                timeline.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES;
                VkPhysicalDeviceFeatures2 features{};
                features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
                features.pNext = &timeline;
                vkGetPhysicalDeviceFeatures2(gpu, &features);
                if (!timeline.timelineSemaphore) continue;
                uint32_t n = 0;
                vkGetPhysicalDeviceQueueFamilyProperties(gpu, &n, nullptr);
                std::vector<VkQueueFamilyProperties> queues(n);
                vkGetPhysicalDeviceQueueFamilyProperties(gpu, &n, queues.data());
                for (uint32_t i = 0; i < n; ++i) {
                    const auto required = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
                    if ((queues[i].queueFlags & required) != required) continue;
                    std::puts(props.deviceName);
                    result = exercise(instance, gpu, i);
                    break;
                }
                if (result != 0 && result != 77) break;
            }
    }
    vkDestroyInstance(instance, nullptr);
    return result;
} catch (const std::exception& failure) {
    std::puts(failure.what());
    return 8;
}
