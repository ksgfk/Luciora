package dev.luciora.client;

import com.mojang.renderpearl.backend.vulkan.VulkanDevice;
import dev.luciora.bridge.LatencyDriver;
import dev.luciora.bridge.RuntimeBridge;
import dev.luciora.bridge.RuntimeLayouts;
import dev.luciora.client.config.ReflexConfig;
import dev.luciora.client.reflex.ReflexController;
import dev.luciora.client.reflex.VulkanReflex;
import java.nio.file.Path;
import java.util.Objects;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

public final class LucioraClient {
    private static final Logger LOGGER = LoggerFactory.getLogger("Luciora");
    private final ReflexConfig reflexConfig;
    private final Path nativeCacheDir;
    private final ReflexController reflex;
    private VulkanDevice owner;
    private RuntimeBridge runtime;

    public LucioraClient(ReflexConfig reflexConfig, Path nativeCacheDir) {
        this.reflexConfig = Objects.requireNonNull(reflexConfig, "reflexConfig");
        this.nativeCacheDir = Objects.requireNonNull(nativeCacheDir, "nativeCacheDir");
        this.reflex = new ReflexController(this.reflexConfig);
    }

    public ReflexConfig reflexConfig() { return reflexConfig; }
    public ReflexController reflex() { return reflex; }

    public void openDevice(VulkanDevice device, RuntimeLayouts.Device descriptor) {
        if (owner != null) return;
        RuntimeBridge opened = null;
        int result = LatencyDriver.ERROR;
        try {
            opened = new RuntimeBridge(nativeCacheDir);
            result = opened.open(descriptor);
            if (result != LatencyDriver.OK) throw new IllegalStateException("Runtime status " + result);
            int revision = VulkanReflex.revision(device.vkDevice().getPhysicalDevice());
            boolean available = opened.available();
            if (available) reflex.onDeviceReady(opened, revision);
            else reflex.onDeviceUnsupported(revision);
            runtime = opened;
            owner = device;
            LOGGER.info("Borrowed Vulkan device: {}, NV_low_latency2 revision {}, Reflex available: {}",
                    device.getDeviceInfo().name(), revision, available);
        } catch (Exception | LinkageError failure) {
            reflex.onRuntimeUnavailable(result == LatencyDriver.OK ? LatencyDriver.ERROR : result);
            if (opened != null) opened.close();
            runtime = null;
            owner = null;
            LOGGER.warn("Runtime unavailable, keeping vanilla pacing", failure);
        }
    }

    public boolean owns(VulkanDevice device) {
        return device != null && owner == device;
    }

    public void closeDevice(VulkanDevice device) {
        if (!owns(device)) return;
        try {
            reflex.onDeviceClosing();
        } finally {
            owner = null;
            RuntimeBridge current = runtime;
            runtime = null;
            try {
                if (current != null) current.close();
            } finally {
                reflex.awaitPendingWork();
            }
        }
        LOGGER.info("Released borrowed Vulkan device");
    }
}
