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

struct LayerState {
    PFN_vkGetInstanceProcAddr InstanceProc{};
    PFN_vkGetDeviceProcAddr DeviceProc{};
    PFN_GetPhysicalDeviceProcAddr PhysicalProc{};
    VkInstance CurrentInstance{};
    VkDevice CurrentDevice{};
    VkDeviceSize CoherentAtomSize{};
    std::atomic<bool> MaskCounter{}, Dedicated{};

    std::mutex GateMutex;
    std::condition_variable GateChanged;
    std::atomic<int> PauseSite{};
    bool AtGate{}, GateExpired{};

    std::atomic<Operation> Armed{};
    std::atomic<VkResult> Injected{}, CreateError{}, MapError{};
    std::atomic<int> Hits{}, Acquisitions{}, Presentations{}, IdleCalls{}, FailedCreates{}, CounterReads{}, Submissions{}, CreatedChains{};
};

LayerState& layerState() {
    static LayerState state;
    return state;
}

void checkpoint(Operation site) {
    auto& state = layerState();
    std::unique_lock lock(state.GateMutex);
    if (state.PauseSite != site) return;
    state.AtGate = true;
    state.GateChanged.notify_all();
    if (!state.GateChanged.wait_for(lock, std::chrono::seconds(10), [&state] { return state.PauseSite == None; })) {
        state.PauseSite = None;
        state.GateExpired = true;
    }
    state.AtGate = false;
    state.GateChanged.notify_all();
}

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
    radray::set<VkPhysicalDevice> SyntheticIds;
    bool ConsumeId{};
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
    auto& state = layerState();
    auto& latency = mockLatency();
    const auto next = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(state.InstanceProc(state.CurrentInstance, "vkEnumerateDeviceExtensionProperties"));
    if (!latency.Enabled || layer) return next(physical, layer, count, properties);
    uint32_t available{};
    auto status = next(physical, nullptr, &available, nullptr);
    if (status != VK_SUCCESS) return status;
    radray::vector<VkExtensionProperties> list(available);
    status = next(physical, nullptr, &available, list.data());
    if (status != VK_SUCCESS) return status;
    list.resize(available);
    // The latency mock owns the ID when a software driver has no presentation-ID extension.
    // All real acquire, present and semaphore operations still go through the device.
    if (std::ranges::none_of(list, [](const auto& ext) {
            return std::strcmp(ext.extensionName, VK_KHR_PRESENT_ID_EXTENSION_NAME) == 0 ||
                   std::strcmp(ext.extensionName, VK_KHR_PRESENT_ID_2_EXTENSION_NAME) == 0;
        })) {
        std::lock_guard lock(latency.Mutex);
        latency.SyntheticIds.insert(physical);
        list.push_back({VK_KHR_PRESENT_ID_EXTENSION_NAME, VK_KHR_PRESENT_ID_SPEC_VERSION});
    }
    std::erase_if(list, [](const auto& ext) { return std::strcmp(ext.extensionName, VK_NV_LOW_LATENCY_2_EXTENSION_NAME) == 0; });
    list.push_back({VK_NV_LOW_LATENCY_2_EXTENSION_NAME, VK_NV_LOW_LATENCY_2_SPEC_VERSION});
    const auto written = properties ? std::min<size_t>(*count, list.size()) : list.size();
    if (properties) std::copy_n(list.begin(), written, properties);
    *count = static_cast<uint32_t>(written);
    return written < list.size() ? VK_INCOMPLETE : VK_SUCCESS;
}

template <class Info, class Call>
auto withoutEntry(Info& info, VkStructureType type, Call next) {
    auto* link = reinterpret_cast<VkBaseOutStructure*>(&info);
    while (link->pNext && link->pNext->sType != type) link = link->pNext;
    auto* entry = link->pNext;
    if (entry) link->pNext = entry->pNext;
    const auto result = next(entry);
    if (entry) link->pNext = entry;
    return result;
}

VKAPI_ATTR void VKAPI_CALL deviceFeatures(VkPhysicalDevice physical, VkPhysicalDeviceFeatures2* features) {
    auto& state = layerState();
    auto& latency = mockLatency();
    const auto next = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2>(state.InstanceProc(state.CurrentInstance, "vkGetPhysicalDeviceFeatures2"));
    if (!latency.Enabled) return next(physical, features);
    bool synthetic;
    {
        std::lock_guard lock(latency.Mutex);
        synthetic = latency.SyntheticIds.contains(physical);
    }
    if (!synthetic) return next(physical, features);
    withoutEntry(*features, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR, [&](auto* entry) {
        next(physical, features);
        if (entry) reinterpret_cast<VkPhysicalDevicePresentIdFeaturesKHR*>(entry)->presentId = VK_TRUE;
        return VK_SUCCESS;
    });
}

VKAPI_ATTR VkResult VKAPI_CALL surfaceCapabilities(VkPhysicalDevice physical, const VkPhysicalDeviceSurfaceInfo2KHR* info, VkSurfaceCapabilities2KHR* caps) {
    auto& state = layerState();
    auto& latency = mockLatency();
    const auto next = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR>(state.InstanceProc(state.CurrentInstance, "vkGetPhysicalDeviceSurfaceCapabilities2KHR"));
    auto* link = reinterpret_cast<VkBaseOutStructure*>(caps);
    while (link->pNext && link->pNext->sType != VK_STRUCTURE_TYPE_LATENCY_SURFACE_CAPABILITIES_NV) link = link->pNext;
    if (!latency.Enabled || !link->pNext) return next(physical, info, caps);
    auto* entry = link->pNext;
    link->pNext = entry->pNext;
    const auto status = next(physical, info, caps);
    link->pNext = entry;
    if (status != VK_SUCCESS) return status;
    auto* output = reinterpret_cast<VkLatencySurfaceCapabilitiesNV*>(entry);
    const auto modes = reinterpret_cast<PFN_vkGetPhysicalDeviceSurfacePresentModesKHR>(state.InstanceProc(state.CurrentInstance, "vkGetPhysicalDeviceSurfacePresentModesKHR"));
    return modes(physical, info->surface, &output->presentModeCount, output->pPresentModes);
}

bool take(Operation operation) {
    auto& state = layerState();
    if (!state.Armed.compare_exchange_strong(operation, None)) return false;
    ++state.Hits;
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
    auto& state = layerState();
    auto* link = findLink<VkInstanceCreateInfo, VkLayerInstanceCreateInfo>(info, VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO);
    if (!link) return VK_ERROR_INITIALIZATION_FAILED;
    state.InstanceProc = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    state.PhysicalProc = link->u.pLayerInfo->pfnNextGetPhysicalDeviceProcAddr;
    link->u.pLayerInfo = link->u.pLayerInfo->pNext;
    auto create = reinterpret_cast<PFN_vkCreateInstance>(state.InstanceProc(nullptr, "vkCreateInstance"));
    VkResult status = create(info, allocator, instance);
    if (status == VK_SUCCESS) state.CurrentInstance = *instance;
    return status;
}

VKAPI_ATTR VkResult VKAPI_CALL createDevice(VkPhysicalDevice physical, const VkDeviceCreateInfo* info,
                                            const VkAllocationCallbacks* allocator, VkDevice* device) {
    auto& state = layerState();
    auto& latency = mockLatency();
    auto* link = findLink<VkDeviceCreateInfo, VkLayerDeviceCreateInfo>(info, VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO);
    if (!link) return VK_ERROR_INITIALIZATION_FAILED;
    auto next = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    state.DeviceProc = link->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    link->u.pLayerInfo = link->u.pLayerInfo->pNext;
    auto create = reinterpret_cast<PFN_vkCreateDevice>(next(state.CurrentInstance, "vkCreateDevice"));
    auto filtered = *info;
    radray::vector<const char*> names;
    if (latency.Enabled) {
        std::lock_guard lock(latency.Mutex);
        latency.ConsumeId = latency.SyntheticIds.contains(physical);
        for (uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
            const char* name = info->ppEnabledExtensionNames[i];
            if (std::strcmp(name, VK_NV_LOW_LATENCY_2_EXTENSION_NAME) == 0 ||
                (latency.ConsumeId && std::strcmp(name, VK_KHR_PRESENT_ID_EXTENSION_NAME) == 0)) continue;
            names.push_back(name);
        }
        filtered.enabledExtensionCount = static_cast<uint32_t>(names.size());
        filtered.ppEnabledExtensionNames = names.data();
    }
    const auto invoke = [&](auto*) { return create(physical, &filtered, allocator, device); };
    VkResult status = latency.ConsumeId ? withoutEntry(filtered, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR, invoke)
                                        : create(physical, &filtered, allocator, device);
    if (status == VK_SUCCESS) {
        state.CurrentDevice = *device;
        VkPhysicalDeviceProperties properties{};
        auto getProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(next(state.CurrentInstance, "vkGetPhysicalDeviceProperties"));
        getProperties(physical, &properties);
        state.CoherentAtomSize = properties.limits.nonCoherentAtomSize;
    }
    return status;
}

template <class F>
F downstream(const char* name) {
    auto& state = layerState();
    return reinterpret_cast<F>(state.DeviceProc(state.CurrentDevice, name));
}

VKAPI_ATTR VkResult VKAPI_CALL counter(VkDevice device, VkSemaphore semaphore, uint64_t* value) {
    auto& state = layerState();
    ++state.CounterReads;
    if (take(Timeline)) return state.Injected;
    if (state.MaskCounter.load()) {
        *value = 0;
        return VK_SUCCESS;
    }
    return downstream<PFN_vkGetSemaphoreCounterValue>("vkGetSemaphoreCounterValue")(device, semaphore, value);
}
VKAPI_ATTR VkResult VKAPI_CALL mapMemory(VkDevice device, VkDeviceMemory memory, VkDeviceSize offset,
                                         VkDeviceSize size, VkMemoryMapFlags flags, void** output) {
    auto& state = layerState();
    if (auto error = state.MapError.load(); error != VK_SUCCESS) {
        ++state.Hits;
        return error;
    }
    return downstream<PFN_vkMapMemory>("vkMapMemory")(device, memory, offset, size, flags, output);
}
VKAPI_ATTR void VKAPI_CALL bufferRequirements(VkDevice device, const VkBufferMemoryRequirementsInfo2* info,
                                              VkMemoryRequirements2* requirements) {
    downstream<PFN_vkGetBufferMemoryRequirements2>("vkGetBufferMemoryRequirements2")(device, info, requirements);
    if (!layerState().Dedicated) return;
    // A VMA suballocation could otherwise reuse a block already mapped by the upload pool.
    for (auto* item = static_cast<VkBaseOutStructure*>(requirements->pNext); item; item = item->pNext) {
        if (item->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS)
            reinterpret_cast<VkMemoryDedicatedRequirements*>(item)->requiresDedicatedAllocation = VK_TRUE;
    }
}
VKAPI_ATTR VkResult VKAPI_CALL image(VkDevice device, const VkImageCreateInfo* info,
                                     const VkAllocationCallbacks* allocator, VkImage* output) {
    if (take(Image)) return layerState().Injected;
    return downstream<PFN_vkCreateImage>("vkCreateImage")(device, info, allocator, output);
}
VKAPI_ATTR void VKAPI_CALL updateDescriptors(VkDevice device, uint32_t count, const VkWriteDescriptorSet* writes,
                                             uint32_t copies, const VkCopyDescriptorSet* copy) {
    auto& state = layerState();
    if (state.Armed == ObserveOutputWrites && count == 2 && writes[0].dstSet == writes[1].dstSet) ++state.Hits;
    downstream<PFN_vkUpdateDescriptorSets>("vkUpdateDescriptorSets")(device, count, writes, copies, copy);
}

VKAPI_ATTR VkResult VKAPI_CALL submit(VkQueue queue, uint32_t count, const VkSubmitInfo* submits, VkFence fence) {
    auto& state = layerState();
    auto& latency = mockLatency();
    if (state.Armed == ObserveCompletionSignals) {
        for (uint32_t i = 0; i < count; ++i) {
            for (auto* next = static_cast<const VkBaseInStructure*>(submits[i].pNext); next; next = next->pNext) {
                if (next->sType != VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO) continue;
                const auto* timeline = reinterpret_cast<const VkTimelineSemaphoreSubmitInfo*>(next);
                // The binary WSI semaphore has a zero placeholder in the parallel value array.
                for (uint32_t j = 0; j < timeline->signalSemaphoreValueCount; ++j)
                    if (timeline->pSignalSemaphoreValues[j]) ++state.Hits;
            }
        }
    }
    ++state.Submissions;
    if (take(Submit)) return state.Injected;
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
    auto& state = layerState();
    auto& latency = mockLatency();
    ++state.Presentations;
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
    if (state.Injected == VK_ERROR_OUT_OF_HOST_MEMORY && take(Present)) return VK_ERROR_OUT_OF_HOST_MEMORY;
    // Complete the real presentation and its semaphore wait before substituting WSI status.
    const auto next = downstream<PFN_vkQueuePresentKHR>("vkQueuePresentKHR");
    auto filtered = *info;
    auto status = latency.ConsumeId ? withoutEntry(filtered, VK_STRUCTURE_TYPE_PRESENT_ID_KHR, [&](auto*) { return next(queue, &filtered); })
                                    : next(queue, info);
    const bool presented = status == VK_SUCCESS || status == VK_SUBOPTIMAL_KHR;
    if (state.PauseSite == Present && presented)
        downstream<PFN_vkQueueWaitIdle>("vkQueueWaitIdle")(queue);
    checkpoint(Present);
    return presented && take(Present) ? state.Injected.load() : status;
}
VKAPI_ATTR VkResult VKAPI_CALL acquire(VkDevice device, VkSwapchainKHR chain, uint64_t timeout,
                                       VkSemaphore semaphore, VkFence fence, uint32_t* index) {
    auto& state = layerState();
    auto& latency = mockLatency();
    ++state.Acquisitions;
    checkpoint(Acquire);
    const auto result = state.Injected.load();
    if (state.Armed == Acquire && result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR && take(Acquire)) return result;
    auto status = downstream<PFN_vkAcquireNextImageKHR>("vkAcquireNextImageKHR")(device, chain, timeout, semaphore, fence, index);
    return (status == VK_SUCCESS || status == VK_SUBOPTIMAL_KHR) && take(Acquire) ? state.Injected.load() : status;
}
VKAPI_ATTR VkResult VKAPI_CALL swapchain(VkDevice device, const VkSwapchainCreateInfoKHR* info,
                                         const VkAllocationCallbacks* allocator, VkSwapchainKHR* result) {
    auto& state = layerState();
    auto& latency = mockLatency();
    ++state.CreatedChains;
    if (auto error = state.CreateError.load(); error != VK_SUCCESS) {
        ++state.FailedCreates;
        return error;
    }
    auto filtered = *info;
    const auto* head = static_cast<const VkBaseInStructure*>(info->pNext);
    if (latency.Enabled && head && head->sType == VK_STRUCTURE_TYPE_SWAPCHAIN_LATENCY_CREATE_INFO_NV) filtered.pNext = head->pNext;
    return downstream<PFN_vkCreateSwapchainKHR>("vkCreateSwapchainKHR")(device, &filtered, allocator, result);
}
VKAPI_ATTR VkResult VKAPI_CALL idle(VkDevice device) {
    ++layerState().IdleCalls;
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
        const char* Name;
        PFN_vkVoidFunction Function;
    };
    if (latency.Enabled) {
        const Entry mock[]{
            {"vkSetLatencySleepModeNV", reinterpret_cast<PFN_vkVoidFunction>(setSleepMode)},
            {"vkLatencySleepNV", reinterpret_cast<PFN_vkVoidFunction>(latencySleep)},
            {"vkSetLatencyMarkerNV", reinterpret_cast<PFN_vkVoidFunction>(setMarker)},
            {"vkQueueNotifyOutOfBandNV", reinterpret_cast<PFN_vkVoidFunction>(notifyOutOfBand)},
            {"vkGetLatencyTimingsNV", reinterpret_cast<PFN_vkVoidFunction>(getTimings)}};
        for (const auto& entry : mock)
            if (std::strcmp(name, entry.Name) == 0) return entry.Function;
    }
    const Entry entries[]{
        {"vkEnumerateDeviceExtensionProperties", reinterpret_cast<PFN_vkVoidFunction>(deviceExtensions)},
        {"vkGetPhysicalDeviceFeatures2", reinterpret_cast<PFN_vkVoidFunction>(deviceFeatures)},
        {"vkGetPhysicalDeviceFeatures2KHR", reinterpret_cast<PFN_vkVoidFunction>(deviceFeatures)},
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
        if (std::strcmp(name, entry.Name) == 0) return entry.Function;
    return nullptr;
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL getInstanceProc(VkInstance instance, const char* name) {
    auto& state = layerState();
    if (auto function = intercepted(name)) return function;
    return state.InstanceProc ? state.InstanceProc(instance, name) : nullptr;
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL getDeviceProc(VkDevice device, const char* name) {
    if (auto function = intercepted(name)) return function;
    return layerState().DeviceProc(device, name);
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL getPhysicalProc(VkInstance instance, const char* name) {
    auto& state = layerState();
    if (std::strcmp(name, "vkEnumerateDeviceExtensionProperties") == 0) return reinterpret_cast<PFN_vkVoidFunction>(deviceExtensions);
    if (std::strcmp(name, "vkGetPhysicalDeviceFeatures2") == 0 || std::strcmp(name, "vkGetPhysicalDeviceFeatures2KHR") == 0)
        return reinterpret_cast<PFN_vkVoidFunction>(deviceFeatures);
    if (std::strcmp(name, "vkGetPhysicalDeviceSurfaceCapabilities2KHR") == 0) return reinterpret_cast<PFN_vkVoidFunction>(surfaceCapabilities);
    return state.PhysicalProc ? state.PhysicalProc(instance, name) : nullptr;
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
    auto& state = layerState();
    std::unique_lock lock(state.GateMutex);
    if (operation < 0)
        return state.GateChanged.wait_for(lock, std::chrono::seconds(5), [&state] { return state.AtGate; });
    if (operation == None) {
        state.PauseSite = None;
        state.GateChanged.notify_all();
        return !state.GateExpired;
    }
    if (state.PauseSite || state.AtGate) return 0;
    state.PauseSite = operation;
    state.GateExpired = false;
    return 1;
}

extern "C" LUCIORA_LAYER_EXPORT void armSurfaceFault(int operation, int result) {
    auto& state = layerState();
    auto& latency = mockLatency();
    if (operation == MockLatency) {
        std::lock_guard lock(latency.Mutex);
        latency.Enabled = result != 0;
        latency.SyntheticIds.clear();
        latency.ConsumeId = false;
        latency.Frames = {};
        latency.ModeSets = latency.Sleeps = latency.Polls = latency.Interval = 0;
        latency.Boost = false;
        return;
    }
    if (operation == DedicatedBuffers) {
        state.Dedicated = result != 0;
        return;
    }
    // VMA can retry a failed mapping with another memory type.
    if (operation == MapMemory) {
        state.Hits = 0;
        state.MapError = static_cast<VkResult>(result);
        return;
    }
    if (operation == None) state.MapError = VK_SUCCESS;
    if (operation == MaskTimeline) {
        state.MaskCounter = result != 0;
        return;
    }
    if (operation == CreateSwapchain) {
        if (result) state.FailedCreates = 0;
        state.CreateError = static_cast<VkResult>(result);
        return;
    }
    state.Injected = static_cast<VkResult>(result);
    state.Hits = state.Acquisitions = state.Presentations = state.IdleCalls = state.Submissions = state.CreatedChains = 0;
    state.Armed = static_cast<Operation>(operation);
}
extern "C" LUCIORA_LAYER_EXPORT uint64_t surfaceTestAtomSize() { return layerState().CoherentAtomSize; }

extern "C" LUCIORA_LAYER_EXPORT int surfaceFaultCounter(int kind) {
    auto& state = layerState();
    auto& latency = mockLatency();
    switch (kind) {
        case 0: return state.Hits;
        case 1: return state.Acquisitions;
        case 2: return state.Presentations;
        case 3: return state.IdleCalls;
        case 4: return state.FailedCreates;
        case 5: return state.CounterReads;
        case 6: return state.Submissions;
        case 7: return state.CreatedChains;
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
