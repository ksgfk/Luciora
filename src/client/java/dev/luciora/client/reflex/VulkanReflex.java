package dev.luciora.client.reflex;

import com.mojang.renderpearl.backend.vulkan.VulkanDevice;
import com.mojang.renderpearl.backend.vulkan.VulkanPhysicalDevice;
import com.mojang.renderpearl.backend.vulkan.VulkanQueue;
import com.mojang.renderpearl.backend.vulkan.init.FeatureSet;
import com.mojang.renderpearl.backend.vulkan.init.VulkanFeature;
import com.mojang.renderpearl.backend.vulkan.init.VulkanPNextStruct;
import dev.luciora.bridge.RuntimeLayouts;
import it.unimi.dsi.fastutil.ints.IntIntPair;
import java.nio.IntBuffer;
import java.util.EnumSet;
import java.util.Set;
import java.util.stream.Collectors;
import org.lwjgl.system.MemoryStack;
import org.lwjgl.vulkan.KHRGetSurfaceCapabilities2;
import org.lwjgl.vulkan.KHRPresentId;
import org.lwjgl.vulkan.NVLowLatency2;
import org.lwjgl.vulkan.VK;
import org.lwjgl.vulkan.VK12;
import org.lwjgl.vulkan.VkExtensionProperties;
import org.lwjgl.vulkan.VkLatencySurfaceCapabilitiesNV;
import org.lwjgl.vulkan.VkPhysicalDevice;
import org.lwjgl.vulkan.VkPhysicalDevicePresentIdFeaturesKHR;
import org.lwjgl.vulkan.VkPhysicalDeviceSurfaceInfo2KHR;
import org.lwjgl.vulkan.VkSurfaceCapabilities2KHR;

public final class VulkanReflex {
    static final int MIN_REVISION = 2;

    public interface InstanceLayers {
        boolean luciora$validationEnabled();
    }

    public static final FeatureSet FEATURES = new FeatureSet("Luciora Reflex",
            Set.of(KHRPresentId.VK_KHR_PRESENT_ID_EXTENSION_NAME, NVLowLatency2.VK_NV_LOW_LATENCY_2_EXTENSION_NAME),
            Set.of(new VulkanFeature(new VulkanPNextStruct(VkPhysicalDevicePresentIdFeaturesKHR.class), "presentId")),
            physical -> revision(physical) >= MIN_REVISION);

    private VulkanReflex() {}

    public static int revision(VkPhysicalDevice physical) {
        try (MemoryStack stack = MemoryStack.stackPush()) {
            IntBuffer count = stack.ints(0);
            if (VK12.vkEnumerateDeviceExtensionProperties(physical, (String) null, count, null) != VK12.VK_SUCCESS) return 0;
            try (VkExtensionProperties.Buffer props = VkExtensionProperties.calloc(count.get(0))) {
                if (VK12.vkEnumerateDeviceExtensionProperties(physical, (String) null, count, props) != VK12.VK_SUCCESS) return 0;
                for (VkExtensionProperties p : props) {
                    if (NVLowLatency2.VK_NV_LOW_LATENCY_2_EXTENSION_NAME.equals(p.extensionNameString())) return p.specVersion();
                }
            }
            return 0;
        }
    }

    public static boolean optimized(VulkanDevice device, long surface, int mode, MemoryStack stack) {
        if (!device.instance().getEnabledExtensions().contains(KHRGetSurfaceCapabilities2.VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME)) return false;
        VkPhysicalDevice physical = device.vkDevice().getPhysicalDevice();
        var info = VkPhysicalDeviceSurfaceInfo2KHR.calloc(stack).sType$Default().surface(surface);
        var latency = VkLatencySurfaceCapabilitiesNV.calloc(stack).sType$Default();
        var caps = VkSurfaceCapabilities2KHR.calloc(stack).sType$Default().pNext(latency);
        if (KHRGetSurfaceCapabilities2.vkGetPhysicalDeviceSurfaceCapabilities2KHR(physical, info, caps) != VK12.VK_SUCCESS) return false;
        int count = latency.presentModeCount();
        if (count <= 0 || count > 256) return false;
        IntBuffer modes = stack.callocInt(count);
        latency.pPresentModes(modes);
        if (KHRGetSurfaceCapabilities2.vkGetPhysicalDeviceSurfaceCapabilities2KHR(physical, info, caps) != VK12.VK_SUCCESS) return false;
        for (int i = 0; i < latency.presentModeCount(); i++) if (modes.get(i) == mode) return true;
        return false;
    }

    private static RuntimeLayouts.Queue queue(VulkanQueue queue, int type, IntIntPair index) {
        return new RuntimeLayouts.Queue(queue.vkQueue().address(), type, queue.queueFamilyIndex(), index.rightInt());
    }

    public static RuntimeLayouts.Device describe(VulkanDevice device, VulkanPhysicalDevice gpu, FeatureSet enabled, boolean pcl) {
        IntIntPair graphics = gpu.graphicsQueueFamilyAndIndex();
        IntIntPair compute = gpu.computeQueueFamilyAndIndex() == null ? graphics : gpu.computeQueueFamilyAndIndex();
        IntIntPair transfer = gpu.transferQueueFamilyAndIndex() == null ? compute : gpu.transferQueueFamilyAndIndex();
        var queues = new RuntimeLayouts.Queue[]{queue(device.graphicsQueue(), 0, graphics),
            queue(device.computeQueue(), 1, compute), queue(device.transferQueue(), 2, transfer)};
        Set<String> names = enabled.features().stream().map(VulkanFeature::name).collect(Collectors.toSet());
        boolean[] features = {names.contains("timelineSemaphore"), names.contains("presentId"), names.contains("presentId2"),
            names.contains("multiDrawIndirect"), names.contains("drawIndirectFirstInstance"), names.contains("samplerAnisotropy"),
            names.contains("fillModeNonSolid"), names.contains("shaderDrawParameters"), names.contains("hostQueryReset"),
            names.contains("synchronization2"), names.contains("vertexAttributeInstanceRateDivisor"), names.contains("multiDraw")};
        boolean validation = ((InstanceLayers) device.instance()).luciora$validationEnabled();
        EnumSet<RuntimeLayouts.BorrowFlag> flags = EnumSet.noneOf(RuntimeLayouts.BorrowFlag.class);
        if (validation) flags.add(RuntimeLayouts.BorrowFlag.VULKAN_VALIDATION);
        if (Boolean.getBoolean("luciora.validation")) flags.add(RuntimeLayouts.BorrowFlag.RHI_VALIDATION);
        if (pcl) flags.add(RuntimeLayouts.BorrowFlag.PCL_STATS);
        return new RuntimeLayouts.Device(device.instance().vkInstance().address(), VK.getFunctionProvider().getFunctionAddress("vkGetInstanceProcAddr"),
                gpu.vkPhysicalDevice().address(), device.vkDevice().address(), queues, device.instance().getEnabledExtensions(), enabled.extensions(), flags, features);
    }
}
