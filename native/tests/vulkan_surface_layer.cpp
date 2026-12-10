#include <radray/platform.h>
#ifdef RADRAY_PLATFORM_WINDOWS
#define LUCIORA_LAYER_EXPORT __declspec(dllexport)
#else
#define LUCIORA_LAYER_EXPORT __attribute__((visibility("default")))
#endif
// This layer runs in an isolated test worker with one live instance and device.
#define VK_NO_PROTOTYPES
#ifdef RADRAY_PLATFORM_WINDOWS
#include <vulkan/vulkan_core.h>
struct VkNegotiateLayerInterface;
// MSVC requires the export on the first declaration, including the one in vk_layer.h.
extern "C" LUCIORA_LAYER_EXPORT VKAPI_ATTR VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface*);
#endif
#include <vulkan/vk_layer.h>
#include <radray/types.h>
#include <algorithm>
#include <cstring>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <utility>

namespace {
PFN_vkGetInstanceProcAddr instanceProc{};
PFN_vkGetDeviceProcAddr deviceProc{};
PFN_GetPhysicalDeviceProcAddr physicalProc{};
VkInstance currentInstance{};
VkDevice currentDevice{};
VkDeviceSize coherentAtomSize{};
std::atomic<bool> maskCounter{}, dedicatedBuffers{};

enum Operation { None,
                 Timeline,
                 Image,
                 Submit,
                 Present,
                 Acquire,
                 MaskTimeline,
                 CreateSwapchain,
                 MapMemory,
                 DedicatedBuffers,
                 ObserveOutputWrites,
                 ObserveCompletionSignals,
                 MockLatency };
std::mutex gateMutex;
std::condition_variable gateChanged;
std::atomic<int> pauseSite{};
bool atGate{}, gateExpired{};
void checkpoint(Operation site) {
    std::unique_lock lock(gateMutex);
    if (pauseSite != site) return;
    atGate = true;
    gateChanged.notify_all();
    if (!gateChanged.wait_for(lock, std::chrono::seconds(10), [] { return pauseSite == None; })) {
        pauseSite = None;
        gateExpired = true;
    }
    atGate = false;
    gateChanged.notify_all();
}
std::atomic<Operation> armed{};
std::atomic<VkResult> injected{}, createError{}, mapError{};
std::atomic<int> hits{}, acquisitions{}, presentations{}, idleCalls{}, failedCreates{}, counterReads{}, submissions{}, createdChains{};

// The mock consumes the NV extension here. The real device still handles WSI and timeline semaphores.
struct LatencyFrame {
    uint64_t Id{};
    uint32_t Markers{};
    bool Submitted{}, Presented{};
    bool Queried{};
};
struct LatencyProbe {
    std::atomic<bool> Enabled{};
    std::mutex Mutex;
    radray::array<LatencyFrame, 64> Frames{};
    uint32_t ModeSets{}, Sleeps{}, Polls{}, Interval{};
    bool Boost{};
};
LatencyProbe& mockLatency() {
    static LatencyProbe probe;
    return probe;
}

LatencyFrame& frameFor(uint64_t id) {
    auto& latency = mockLatency();
    auto& frame = latency.Frames[id % latency.Frames.size()];
    if (frame.Id != id) frame = {.Id = id};
    return frame;
}

VKAPI_ATTR VkResult VKAPI_CALL deviceExtensions(VkPhysicalDevice physical, const char* layer, uint32_t* count, VkExtensionProperties* properties) {
    auto& latency = mockLatency();
    const auto next = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(instanceProc(currentInstance, "vkEnumerateDeviceExtensionProperties"));
    if (!latency.Enabled || layer) return next(physical, layer, count, properties);
    uint32_t available{};
    auto status = next(physical, nullptr, &available, nullptr);
    if (status != VK_SUCCESS) return status;
    radray::vector<VkExtensionProperties> list(available);
    status = next(physical, nullptr, &available, list.data());
    if (status != VK_SUCCESS) return status;
    list.resize(available);
    std::erase_if(list, [](const auto& ext) { return std::strcmp(ext.extensionName, VK_NV_LOW_LATENCY_2_EXTENSION_NAME) == 0; });
    list.push_back({VK_NV_LOW_LATENCY_2_EXTENSION_NAME, VK_NV_LOW_LATENCY_2_SPEC_VERSION});
    const auto written = properties ? std::min<size_t>(*count, list.size()) : list.size();
    if (properties) std::copy_n(list.begin(), written, properties);
    *count = static_cast<uint32_t>(written);
    return written < list.size() ? VK_INCOMPLETE : VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL surfaceCapabilities(VkPhysicalDevice physical, const VkPhysicalDeviceSurfaceInfo2KHR* info, VkSurfaceCapabilities2KHR* caps) {
    auto& latency = mockLatency();
    const auto next = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR>(instanceProc(currentInstance, "vkGetPhysicalDeviceSurfaceCapabilities2KHR"));
    auto* link = reinterpret_cast<VkBaseOutStructure*>(caps);
    while (link->pNext && link->pNext->sType != VK_STRUCTURE_TYPE_LATENCY_SURFACE_CAPABILITIES_NV) link = link->pNext;
    if (!latency.Enabled || !link->pNext) return next(physical, info, caps);
    auto* entry = link->pNext;
    link->pNext = entry->pNext;
    const auto status = next(physical, info, caps);
    link->pNext = entry;
    if (status != VK_SUCCESS) return status;
    auto* output = reinterpret_cast<VkLatencySurfaceCapabilitiesNV*>(entry);
    const auto modes = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfacePresentModesKHR>(instanceProc(currentInstance, "vkGetPhysicalDeviceSurfacePresentModesKHR"));
    return modes(physical, info->surface, &output->presentModeCount, output->pPresentModes);
}

bool take(Operation operation) {
    if (!armed.compare_exchange_strong(operation, None)) return false;
    ++hits;
    return true;
}

template <class Info, class Link>
Link* findLink(const Info* info, VkStructureType type) {
    auto* next = static_cast<const VkBaseInStructure*>(info->pNext);
    for (; next; next = next->pNext) {
        if (next->sType != type) continue;
        auto* link = reinterpret_cast<const Link*>(next);
        if (link->function == VK_LAYER_LINK_INFO) return const_cast<Link*>(link);
    }
    return nullptr;
}

VKAPI_ATTR VkResult VKAPI_CALL createInstance(const VkInstanceCreateInfo* info,
                                              const VkAllocationCallbacks* allocator, VkInstance* instance) {
    auto* link = findLink<VkInstanceCreateInfo, VkLayerInstanceCreateInfo>(info, VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO);
    if (!link) return VK_ERROR_INITIALIZATION_FAILED;
    instanceProc = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    physicalProc = link->u.pLayerInfo->pfnNextGetPhysicalDeviceProcAddr;
    link->u.pLayerInfo = link->u.pLayerInfo->pNext;
    auto create = reinterpret_cast<PFN_vkCreateInstance>(instanceProc(nullptr, "vkCreateInstance"));
    VkResult status = create(info, allocator, instance);
    if (status == VK_SUCCESS) currentInstance = *instance;
    return status;
}

VKAPI_ATTR VkResult VKAPI_CALL createDevice(VkPhysicalDevice physical, const VkDeviceCreateInfo* info,
                                            const VkAllocationCallbacks* allocator, VkDevice* device) {
    auto& latency = mockLatency();
    auto* link = findLink<VkDeviceCreateInfo, VkLayerDeviceCreateInfo>(info, VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO);
    if (!link) return VK_ERROR_INITIALIZATION_FAILED;
    auto next = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    deviceProc = link->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    link->u.pLayerInfo = link->u.pLayerInfo->pNext;
    auto create = reinterpret_cast<PFN_vkCreateDevice>(next(currentInstance, "vkCreateDevice"));
    auto filtered = *info;
    radray::vector<const char*> names;
    if (latency.Enabled) {
        for (uint32_t i = 0; i < info->enabledExtensionCount; ++i)
            if (std::strcmp(info->ppEnabledExtensionNames[i], VK_NV_LOW_LATENCY_2_EXTENSION_NAME) != 0) names.push_back(info->ppEnabledExtensionNames[i]);
        filtered.enabledExtensionCount = static_cast<uint32_t>(names.size());
        filtered.ppEnabledExtensionNames = names.data();
    }
    VkResult status = create(physical, &filtered, allocator, device);
    if (status == VK_SUCCESS) {
        currentDevice = *device;
        VkPhysicalDeviceProperties properties{};
        auto getProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(next(currentInstance, "vkGetPhysicalDeviceProperties"));
        getProperties(physical, &properties);
        coherentAtomSize = properties.limits.nonCoherentAtomSize;
    }
    return status;
}

template <class F>
F downstream(const char* name) {
    return reinterpret_cast<F>(deviceProc(currentDevice, name));
}

VKAPI_ATTR VkResult VKAPI_CALL counter(VkDevice device, VkSemaphore semaphore, uint64_t* value) {
    ++counterReads;
    if (take(Timeline)) return injected;
    if (maskCounter.load()) {
        *value = 0;
        return VK_SUCCESS;
    }
    return downstream<PFN_vkGetSemaphoreCounterValue>("vkGetSemaphoreCounterValue")(device, semaphore, value);
}
VKAPI_ATTR VkResult VKAPI_CALL mapMemory(VkDevice device, VkDeviceMemory memory, VkDeviceSize offset,
                                         VkDeviceSize size, VkMemoryMapFlags flags, void** output) {
    if (auto error = mapError.load(); error != VK_SUCCESS) {
        ++hits;
        return error;
    }
    return downstream<PFN_vkMapMemory>("vkMapMemory")(device, memory, offset, size, flags, output);
}
VKAPI_ATTR void VKAPI_CALL bufferRequirements(VkDevice device, const VkBufferMemoryRequirementsInfo2* info,
                                              VkMemoryRequirements2* requirements) {
    downstream<PFN_vkGetBufferMemoryRequirements2>("vkGetBufferMemoryRequirements2")(device, info, requirements);
    if (!dedicatedBuffers) return;
    // A VMA suballocation could otherwise reuse a block already mapped by the upload pool.
    for (auto* item = static_cast<VkBaseOutStructure*>(requirements->pNext); item; item = item->pNext) {
        if (item->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS)
            reinterpret_cast<VkMemoryDedicatedRequirements*>(item)->requiresDedicatedAllocation = VK_TRUE;
    }
}
VKAPI_ATTR VkResult VKAPI_CALL image(VkDevice device, const VkImageCreateInfo* info,
                                     const VkAllocationCallbacks* allocator, VkImage* output) {
    if (take(Image)) return injected;
    return downstream<PFN_vkCreateImage>("vkCreateImage")(device, info, allocator, output);
}
VKAPI_ATTR void VKAPI_CALL updateDescriptors(VkDevice device, uint32_t count, const VkWriteDescriptorSet* writes,
                                             uint32_t copies, const VkCopyDescriptorSet* copy) {
    if (armed == ObserveOutputWrites && count == 2 && writes[0].dstSet == writes[1].dstSet) ++hits;
    downstream<PFN_vkUpdateDescriptorSets>("vkUpdateDescriptorSets")(device, count, writes, copies, copy);
}

VKAPI_ATTR VkResult VKAPI_CALL submit(VkQueue queue, uint32_t count, const VkSubmitInfo* submits, VkFence fence) {
    auto& latency = mockLatency();
    if (armed == ObserveCompletionSignals) {
        for (uint32_t i = 0; i < count; ++i) {
            for (auto* next = static_cast<const VkBaseInStructure*>(submits[i].pNext); next; next = next->pNext) {
                if (next->sType != VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO) continue;
                const auto* timeline = reinterpret_cast<const VkTimelineSemaphoreSubmitInfo*>(next);
                // The binary WSI semaphore has a zero placeholder in the parallel value array.
                for (uint32_t j = 0; j < timeline->signalSemaphoreValueCount; ++j)
                    if (timeline->pSignalSemaphoreValues[j]) ++hits;
            }
        }
    }
    ++submissions;
    if (take(Submit)) return injected;
    radray::vector<VkSubmitInfo> filtered;
    if (latency.Enabled) {
        filtered.assign(submits, submits + count);
        for (auto& submit : filtered) {
            const auto* head = static_cast<const VkBaseInStructure*>(submit.pNext);
            if (head && head->sType == VK_STRUCTURE_TYPE_LATENCY_SUBMISSION_PRESENT_ID_NV) {
                std::lock_guard lock(latency.Mutex);
                frameFor(reinterpret_cast<const VkLatencySubmissionPresentIdNV*>(head)->presentID).Submitted = true;
                submit.pNext = head->pNext;
            }
        }
        submits = filtered.data();
    }
    const auto status = downstream<PFN_vkQueueSubmit>("vkQueueSubmit")(queue, count, submits, fence);
    checkpoint(Submit);
    return status;
}
VKAPI_ATTR VkResult VKAPI_CALL present(VkQueue queue, const VkPresentInfoKHR* info) {
    auto& latency = mockLatency();
    ++presentations;
    if (latency.Enabled) {
        for (auto* item = static_cast<const VkBaseInStructure*>(info->pNext); item; item = item->pNext) {
            const uint64_t* ids{};
            if (item->sType == VK_STRUCTURE_TYPE_PRESENT_ID_KHR) ids = reinterpret_cast<const VkPresentIdKHR*>(item)->pPresentIds;
            if (item->sType == VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR) ids = reinterpret_cast<const VkPresentId2KHR*>(item)->pPresentIds;
            if (ids) {
                std::lock_guard lock(latency.Mutex);
                frameFor(*ids).Presented = true;
            }
        }
    }
    // Allocation failure leaves the image acquired and its wait semaphore untouched.
    if (injected == VK_ERROR_OUT_OF_HOST_MEMORY && take(Present)) return VK_ERROR_OUT_OF_HOST_MEMORY;
    // Complete the real presentation and its semaphore wait before substituting WSI status.
    auto status = downstream<PFN_vkQueuePresentKHR>("vkQueuePresentKHR")(queue, info);
    const bool presented = status == VK_SUCCESS || status == VK_SUBOPTIMAL_KHR;
    if (pauseSite == Present && presented)
        downstream<PFN_vkQueueWaitIdle>("vkQueueWaitIdle")(queue);
    checkpoint(Present);
    return presented && take(Present) ? injected.load() : status;
}
VKAPI_ATTR VkResult VKAPI_CALL acquire(VkDevice device, VkSwapchainKHR chain, uint64_t timeout,
                                       VkSemaphore semaphore, VkFence fence, uint32_t* index) {
    auto& latency = mockLatency();
    ++acquisitions;
    checkpoint(Acquire);
    const auto result = injected.load();
    if (armed == Acquire && result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR && take(Acquire)) return result;
    auto status = downstream<PFN_vkAcquireNextImageKHR>("vkAcquireNextImageKHR")(device, chain, timeout, semaphore, fence, index);
    return (status == VK_SUCCESS || status == VK_SUBOPTIMAL_KHR) && take(Acquire) ? injected.load() : status;
}
VKAPI_ATTR VkResult VKAPI_CALL swapchain(VkDevice device, const VkSwapchainCreateInfoKHR* info,
                                         const VkAllocationCallbacks* allocator, VkSwapchainKHR* result) {
    auto& latency = mockLatency();
    ++createdChains;
    if (auto error = createError.load(); error != VK_SUCCESS) {
        ++failedCreates;
        return error;
    }
    auto filtered = *info;
    const auto* head = static_cast<const VkBaseInStructure*>(info->pNext);
    if (latency.Enabled && head && head->sType == VK_STRUCTURE_TYPE_SWAPCHAIN_LATENCY_CREATE_INFO_NV) filtered.pNext = head->pNext;
    return downstream<PFN_vkCreateSwapchainKHR>("vkCreateSwapchainKHR")(device, &filtered, allocator, result);
}
VKAPI_ATTR VkResult VKAPI_CALL idle(VkDevice device) {
    ++idleCalls;
    return downstream<PFN_vkDeviceWaitIdle>("vkDeviceWaitIdle")(device);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL getDeviceProc(VkDevice device, const char* name);
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL getInstanceProc(VkInstance instance, const char* name);

VKAPI_ATTR VkResult VKAPI_CALL setSleepMode(VkDevice, VkSwapchainKHR, const VkLatencySleepModeInfoNV* info) {
    auto& latency = mockLatency();
    std::lock_guard lock(latency.Mutex);
    if (info && info->lowLatencyMode) {
        ++latency.ModeSets;
        latency.Interval = info->minimumIntervalUs;
        latency.Boost = info->lowLatencyBoost;
    }
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL latencySleep(VkDevice device, VkSwapchainKHR, const VkLatencySleepInfoNV* info) {
    auto& latency = mockLatency();
    std::lock_guard lock(latency.Mutex);
    ++latency.Sleeps;
    VkSemaphoreSignalInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, nullptr, info->signalSemaphore, info->value};
    return downstream<PFN_vkSignalSemaphore>("vkSignalSemaphore")(device, &signal);
}

VKAPI_ATTR void VKAPI_CALL setMarker(VkDevice, VkSwapchainKHR, const VkSetLatencyMarkerInfoNV* info) {
    auto& latency = mockLatency();
    std::lock_guard lock(latency.Mutex);
    frameFor(info->presentID).Markers |= 1u << info->marker;
}

VKAPI_ATTR void VKAPI_CALL getTimings(VkDevice, VkSwapchainKHR, VkGetLatencyMarkerInfoNV* info) {
    auto& latency = mockLatency();
    std::lock_guard lock(latency.Mutex);
    ++latency.Polls;
    if (!info->pTimings) {
        info->timingCount = static_cast<uint32_t>(latency.Frames.size());
        return;
    }
    uint32_t written{};
    for (auto& frame : latency.Frames) {
        if (!frame.Presented || !frame.Submitted || written == info->timingCount) continue;
        // The driver can finish a timing report after the frame's GPU fence has signalled.
        if (!std::exchange(frame.Queried, true)) continue;
        auto& report = info->pTimings[written++];
        report.presentID = frame.Id;
        report.inputSampleTimeUs = frame.Id * 100;
        report.osRenderQueueStartTimeUs = report.inputSampleTimeUs + 7;
        report.osRenderQueueEndTimeUs = report.inputSampleTimeUs + 18;
        report.gpuRenderEndTimeUs = report.inputSampleTimeUs + 40;
    }
    info->timingCount = written;
}

VKAPI_ATTR void VKAPI_CALL notifyOutOfBand(VkQueue, const VkOutOfBandQueueTypeInfoNV*) {}

PFN_vkVoidFunction intercepted(const char* name) {
    auto& latency = mockLatency();
    struct Entry {
        const char* name;
        PFN_vkVoidFunction function;
    };
    if (latency.Enabled) {
        const Entry mock[]{
            {"vkSetLatencySleepModeNV", reinterpret_cast<PFN_vkVoidFunction>(setSleepMode)},
            {"vkLatencySleepNV", reinterpret_cast<PFN_vkVoidFunction>(latencySleep)},
            {"vkSetLatencyMarkerNV", reinterpret_cast<PFN_vkVoidFunction>(setMarker)},
            {"vkQueueNotifyOutOfBandNV", reinterpret_cast<PFN_vkVoidFunction>(notifyOutOfBand)},
            {"vkGetLatencyTimingsNV", reinterpret_cast<PFN_vkVoidFunction>(getTimings)}};
        for (const auto& entry : mock)
            if (std::strcmp(name, entry.name) == 0) return entry.function;
    }
    const Entry entries[]{
        {"vkEnumerateDeviceExtensionProperties", reinterpret_cast<PFN_vkVoidFunction>(deviceExtensions)},
        {"vkGetPhysicalDeviceSurfaceCapabilities2KHR", reinterpret_cast<PFN_vkVoidFunction>(surfaceCapabilities)},
        {"vkCreateInstance", reinterpret_cast<PFN_vkVoidFunction>(createInstance)},
        {"vkCreateDevice", reinterpret_cast<PFN_vkVoidFunction>(createDevice)},
        {"vkGetInstanceProcAddr", reinterpret_cast<PFN_vkVoidFunction>(getInstanceProc)},
        {"vkGetDeviceProcAddr", reinterpret_cast<PFN_vkVoidFunction>(getDeviceProc)},
        {"vkGetSemaphoreCounterValue", reinterpret_cast<PFN_vkVoidFunction>(counter)},
        {"vkCreateSwapchainKHR", reinterpret_cast<PFN_vkVoidFunction>(swapchain)},
        {"vkMapMemory", reinterpret_cast<PFN_vkVoidFunction>(mapMemory)},
        {"vkGetBufferMemoryRequirements2", reinterpret_cast<PFN_vkVoidFunction>(bufferRequirements)},
        {"vkGetBufferMemoryRequirements2KHR", reinterpret_cast<PFN_vkVoidFunction>(bufferRequirements)},
        {"vkCreateImage", reinterpret_cast<PFN_vkVoidFunction>(image)},
        {"vkUpdateDescriptorSets", reinterpret_cast<PFN_vkVoidFunction>(updateDescriptors)},
        {"vkQueueSubmit", reinterpret_cast<PFN_vkVoidFunction>(submit)},
        {"vkQueuePresentKHR", reinterpret_cast<PFN_vkVoidFunction>(present)},
        {"vkAcquireNextImageKHR", reinterpret_cast<PFN_vkVoidFunction>(acquire)},
        {"vkDeviceWaitIdle", reinterpret_cast<PFN_vkVoidFunction>(idle)}};
    for (const auto& entry : entries)
        if (std::strcmp(name, entry.name) == 0) return entry.function;
    return nullptr;
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL getInstanceProc(VkInstance instance, const char* name) {
    if (auto function = intercepted(name)) return function;
    return instanceProc ? instanceProc(instance, name) : nullptr;
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL getDeviceProc(VkDevice device, const char* name) {
    if (auto function = intercepted(name)) return function;
    return deviceProc(device, name);
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL getPhysicalProc(VkInstance instance, const char* name) {
    if (std::strcmp(name, "vkEnumerateDeviceExtensionProperties") == 0) return reinterpret_cast<PFN_vkVoidFunction>(deviceExtensions);
    if (std::strcmp(name, "vkGetPhysicalDeviceSurfaceCapabilities2KHR") == 0) return reinterpret_cast<PFN_vkVoidFunction>(surfaceCapabilities);
    return physicalProc ? physicalProc(instance, name) : nullptr;
}
}  // namespace

extern "C" LUCIORA_LAYER_EXPORT VKAPI_ATTR VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* info) {
    if (info->loaderLayerInterfaceVersion < 2) return VK_ERROR_INITIALIZATION_FAILED;
    info->loaderLayerInterfaceVersion = 2;
    info->pfnGetInstanceProcAddr = getInstanceProc;
    info->pfnGetDeviceProcAddr = getDeviceProc;
    info->pfnGetPhysicalDeviceProcAddr = getPhysicalProc;
    return VK_SUCCESS;
}

extern "C" LUCIORA_LAYER_EXPORT int pauseWorker(int operation) {
    std::unique_lock lock(gateMutex);
    if (operation < 0)
        return gateChanged.wait_for(lock, std::chrono::seconds(5), [] { return atGate; });
    if (operation == None) {
        pauseSite = None;
        gateChanged.notify_all();
        return !gateExpired;
    }
    if (pauseSite || atGate) return 0;
    pauseSite = operation;
    gateExpired = false;
    return 1;
}

extern "C" LUCIORA_LAYER_EXPORT void armSurfaceFault(int operation, int result) {
    auto& latency = mockLatency();
    if (operation == MockLatency) {
        std::lock_guard lock(latency.Mutex);
        latency.Enabled = result != 0;
        latency.Frames = {};
        latency.ModeSets = latency.Sleeps = latency.Polls = latency.Interval = 0;
        latency.Boost = false;
        return;
    }
    if (operation == DedicatedBuffers) {
        dedicatedBuffers = result != 0;
        return;
    }
    // VMA can retry a failed mapping with another memory type.
    if (operation == MapMemory) {
        hits = 0;
        mapError = static_cast<VkResult>(result);
        return;
    }
    if (operation == None) mapError = VK_SUCCESS;
    if (operation == MaskTimeline) {
        maskCounter = result != 0;
        return;
    }
    if (operation == CreateSwapchain) {
        if (result) failedCreates = 0;
        createError = static_cast<VkResult>(result);
        return;
    }
    injected = static_cast<VkResult>(result);
    hits = acquisitions = presentations = idleCalls = submissions = createdChains = 0;
    armed = static_cast<Operation>(operation);
}
extern "C" LUCIORA_LAYER_EXPORT uint64_t surfaceTestAtomSize() { return coherentAtomSize; }

extern "C" LUCIORA_LAYER_EXPORT int surfaceFaultCounter(int kind) {
    auto& latency = mockLatency();
    switch (kind) {
        case 0: return hits;
        case 1: return acquisitions;
        case 2: return presentations;
        case 3: return idleCalls;
        case 4: return failedCreates;
        case 5: return counterReads;
        case 6: return submissions;
        case 7: return createdChains;
        case 8: {
            std::lock_guard lock(latency.Mutex);
            return static_cast<int>(latency.ModeSets);
        }
        case 9: {
            std::lock_guard lock(latency.Mutex);
            return static_cast<int>(latency.Sleeps);
        }
        case 10: {
            std::lock_guard lock(latency.Mutex);
            return static_cast<int>(latency.Polls);
        }
        case 11: {
            std::lock_guard lock(latency.Mutex);
            return static_cast<int>(latency.Interval);
        }
        case 12: {
            std::lock_guard lock(latency.Mutex);
            return latency.Boost;
        }
        case 13: {
            std::lock_guard lock(latency.Mutex);
            return static_cast<int>(std::ranges::count_if(latency.Frames, [](const auto& f) { return f.Markers == 255 && f.Submitted && f.Presented; }));
        }
        case 14: {
            std::lock_guard lock(latency.Mutex);
            return static_cast<int>(std::ranges::count_if(latency.Frames, [](const auto& f) { return (f.Markers & 3) == 3 && !f.Presented && !f.Submitted; }));
        }
        default: return -1;
    }
}
