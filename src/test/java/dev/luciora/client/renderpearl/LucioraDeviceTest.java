package dev.luciora.client.renderpearl;

import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.device.DeviceType;
import dev.luciora.bridge.RuntimeLayouts.DeviceInfoData;
import dev.luciora.client.LucioraClient;
import dev.luciora.client.config.LucioraConfig;
import java.nio.ByteOrder;
import java.nio.file.Path;
import org.junit.jupiter.api.BeforeEach;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertSame;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

class LucioraDeviceTest {
    @TempDir Path dir;
    private LucioraForwardingGpuDevice device;

    @BeforeEach
    void setUp() {
        device = device("VULKAN", true);
    }

    private LucioraForwardingGpuDevice device(String backend, boolean reflex) {
        var client = new LucioraClient(LucioraConfig.load(dir, backend), dir);
        var data = new DeviceInfoData("GPU", "driver", 1L << 30, 1L << 34, 0x10de, 2, 32768, 256, 16, -1, reflex);
        return new LucioraForwardingGpuDevice(client, data, true);
    }

    @Test
    void deviceAdvertisesOnlyTheActivePresentationAndLatencyApi() {
        var vulkan = device.getDeviceInfo();
        assertEquals("Luciora Vulkan (RadRay)", vulkan.backendName());
        assertTrue(vulkan.underlyingExtensions().contains("VK_NV_low_latency2"));
        var dx = device("D3D12", true).getDeviceInfo();
        assertEquals("Luciora D3D12 (RadRay)", dx.backendName());
        assertTrue(dx.features().dxgiSurface());
        assertTrue(dx.underlyingExtensions().contains("NVAPI Reflex"));
        assertFalse(dx.underlyingExtensions().contains("VK_NV_low_latency2"));
        assertTrue(device("D3D12", false).getDeviceInfo().underlyingExtensions().isEmpty());
    }

    @Test
    void metadataDoesNotRequireGraphicsMemory() {
        var info = device.getDeviceInfo();
        assertEquals(DeviceType.DISCRETE, info.type());
        assertEquals(16384, info.limits().maxTextureSizeForFormat(GpuFormat.RGBA8_UNORM));
        assertEquals(Integer.MAX_VALUE, info.limits().maxDrawIndirectDrawCount());
        assertFalse(info.features().dxgiSurface());
        try (var huge = device.createBuffer(null, GpuBuffer.USAGE_VERTEX, 1L << 34);
             var texture = device.createTexture("atlas", 1, GpuFormat.RGBA8_UNORM, 16384, 8192, 1, 8);
             var view = device.createTextureView(texture, 2, 4)) {
            assertEquals(1L << 34, huge.size());
            assertEquals(4096, view.getWidth(0));
            assertEquals(1024, view.getHeight(1));
            assertSame(texture, view.texture());
        }
    }

    @Test
    void glyphUploadsCanUseNativeAddressesAndSubrangeMappingsShareStorage() {
        var buffer = device.createBuffer(null, GpuBuffer.USAGE_MAP_WRITE | GpuBuffer.USAGE_COPY_SRC, 128);
        try (var view = buffer.map(false, true)) {
            assertTrue(view.data().isDirect());
            assertEquals(ByteOrder.nativeOrder(), view.data().order());
            view.data().putInt(16, 42);
        }
        try (var view = buffer.map(16, 4, false, true)) {
            assertEquals(4, view.data().capacity());
            assertEquals(42, view.data().getInt());
        }
        assertThrows(IndexOutOfBoundsException.class, () -> buffer.map(120, 16, false, true));
        buffer.close();
        assertThrows(IllegalStateException.class, () -> buffer.map(false, true));
    }

    @Test
    void screenshotReadbackIsZeroFilledAndFenceIsImmediatelyReady() {
        var encoder = device.createCommandEncoder();
        assertSame(encoder, device.createCommandEncoder());
        try (var buffer = device.createBuffer(null, GpuBuffer.USAGE_MAP_READ | GpuBuffer.USAGE_COPY_DST, 64);
             var fence = encoder.createFence(); var read = buffer.map(true, false)) {
            assertTrue(fence.awaitCompletion(0));
            assertFalse(read.data().isDirect());
            assertEquals(0, read.data().getInt(60));
        }
    }
}
