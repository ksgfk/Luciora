package dev.luciora.rhi;

import com.mojang.renderpearl.api.GpuFormat;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.device.DeviceType;
import com.mojang.renderpearl.api.textures.AddressMode;
import com.mojang.renderpearl.api.textures.FilterMode;
import dev.luciora.bridge.GraphicsBackend;
import dev.luciora.bridge.NativeRuntime;
import dev.luciora.bridge.RuntimeLayouts.DeviceInfoData;
import dev.luciora.bridge.RuntimeLayouts.RuntimeFlag;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Path;
import java.util.List;
import java.util.OptionalDouble;
import java.util.Set;
import org.junit.jupiter.api.BeforeEach;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertSame;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.junit.jupiter.api.Assumptions.assumeTrue;

class LucioraDeviceTest {
    @TempDir Path dir;
    private LucioraForwardingGpuDevice device;

    @BeforeEach
    void setUp() {
        device = device("VULKAN", true);
    }

    private LucioraForwardingGpuDevice device(String backend, boolean reflex) {
        var data = new DeviceInfoData("GPU", "driver", 1L << 30, 1L << 34, 0x10de, 2, 32768, 256, 16, -1, reflex);
        return new LucioraForwardingGpuDevice(GraphicsBackend.valueOf(backend), data, true, null, null, ignored -> {});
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
            assertEquals(0, ((LucioraGpuTexture) texture).handle());
            assertEquals(0, ((LucioraGpuTextureView) view).handle());
        }
    }

    @Test
    void stubViewsRejectInvalidAndEmptyRanges() {
        try (var stub = (LucioraGpuTexture) device.createTexture("", 5, GpuFormat.RGBA8_UNORM, 4, 4, 1, 2)) {
            assertThrows(IndexOutOfBoundsException.class, () -> device.createTextureView(stub, 1, 2));
            assertThrows(IndexOutOfBoundsException.class, () -> device.createTextureView(stub, -1, 1));
            assertThrows(IllegalArgumentException.class, () -> device.createTextureView(stub, 0, 0));
            assertThrows(IndexOutOfBoundsException.class, () -> new LucioraGpuTextureView(stub, 0, 1, 1, 1));
            assertThrows(IllegalArgumentException.class, () -> new LucioraGpuTextureView(stub, 0, 1, 0, 0));
        }
    }

    @Test
    void readThenWritePromotesHeapStorageAndPreservesBytes() {
        try (var buffer = device.createBuffer(null, GpuBuffer.USAGE_MAP_READ, 32)) {
            try (var read = buffer.map(8, 4, true, false)) {
                assertFalse(read.data().isDirect());
                read.data().putInt(0, 0x12345678);
            }
            try (var write = buffer.map(4, 12, false, true)) {
                assertTrue(write.data().isDirect());
                assertEquals(0x12345678, write.data().getInt(4));
                write.data().putInt(0, 99);
            }
            try (var read = buffer.map(true, false)) {
                assertTrue(read.data().isDirect());
                assertEquals(99, read.data().getInt(4));
                assertEquals(0x12345678, read.data().getInt(8));
            }
        }
    }

    @Test
    void sectionHeapsIgnoreTransfersWhilePureCopySourcesStillAcceptWrites() {
        int transfer = GpuBuffer.USAGE_COPY_SRC | GpuBuffer.USAGE_COPY_DST;
        var encoder = device.createCommandEncoder();
        for (int use : new int[]{GpuBuffer.USAGE_UNIFORM_TEXEL_BUFFER, GpuBuffer.USAGE_VERTEX, GpuBuffer.USAGE_INDEX}) {
            try (var heap = device.createBuffer(null, use | transfer, 1L << 34)) {
                assertFalse(((LucioraGpuBuffer) heap).staging());
                encoder.writeToBuffer(heap.slice(0, 4), ByteBuffer.allocate(4));
            }
        }
        try (var buffer = device.createBuffer(null, transfer, 8)) {
            encoder.writeToBuffer(buffer.slice(2, 2), ByteBuffer.wrap(new byte[]{12, 13}));
            try (var read = buffer.map(true, false)) {
                assertTrue(read.data().isDirect());
                assertEquals(13, read.data().get(3));
            }
        }
    }

    @Test
    void transientTransfersPreservePositionsAndAlignment() {
        var memory = device.createCommandEncoder().transientMemory();
        var a = ByteBuffer.wrap(new byte[]{9, 2, 3, 9}).position(1).limit(3);
        var b = ByteBuffer.allocateDirect(1).put(0, (byte) 4);
        var combined = memory.uploadStaging(List.of(a, b), 4, GpuBuffer.USAGE_COPY_SRC);
        try (var mapped = combined.map(true, false)) {
            assertTrue(mapped.data().isDirect());
            assertEquals(8, mapped.data().remaining());
            assertEquals(2, mapped.data().get(0));
            assertEquals(3, mapped.data().get(1));
            assertEquals(4, mapped.data().get(4));
        }
        var slices = memory.multiUploadStaging(List.of(b, a), 1, GpuBuffer.USAGE_COPY_SRC);
        try (var first = slices.getFirst().map(true, false); var second = slices.getLast().map(true, false)) {
            assertEquals(4, first.data().get(0));
            assertEquals(3, second.data().get(1));
        }
        assertEquals(1, a.position());
        assertEquals(3, a.limit());
        assertFalse(((LucioraGpuBuffer) memory.uploadGpu(List.of(a, b), 4, GpuBuffer.USAGE_VERTEX).buffer()).staging());
        assertThrows(IllegalArgumentException.class, () -> memory.uploadStaging(a, 0, GpuBuffer.USAGE_COPY_SRC));
        assertThrows(ArithmeticException.class, () -> memory.uploadStaging(List.of(a, b), Long.MAX_VALUE, GpuBuffer.USAGE_COPY_SRC));
    }

    @Test
    void realDeviceRoutesAttachmentsAndUploadsStridedSlices() throws Exception {
        assumeTrue(System.getProperty("os.name").startsWith("Windows"));
        for (var backend : GraphicsBackend.values()) {
            try (var bridge = new NativeRuntime(dir)) {
                var info = bridge.open(0, Set.of(RuntimeFlag.VALIDATION), backend);
                var gpu = new LucioraForwardingGpuDevice(backend, info, true, bridge, null, ignored -> {});
                var encoder = gpu.createCommandEncoder();
                try (var fbo = gpu.createTexture("atlas", 15, GpuFormat.RGBA8_UNORM, 16384, 8192, 1, 1);
                     var array = gpu.createTexture("array", 5, GpuFormat.RGBA8_UNORM, 4, 4, 6, 1);
                     var arrayView = gpu.createTextureView(array);
                     var baseOnly = gpu.createSampler(AddressMode.REPEAT, AddressMode.REPEAT, FilterMode.LINEAR, FilterMode.LINEAR,
                             info.maxAnisotropy(), OptionalDouble.of(0));
                     var sampler = gpu.createSampler(AddressMode.CLAMP_TO_EDGE, AddressMode.REPEAT, FilterMode.LINEAR, FilterMode.NEAREST, 1, OptionalDouble.empty())) {
                    assertFalse(((LucioraGpuTexture) fbo).managed());
                    assertFalse(((LucioraGpuTexture) array).managed());
                    assertEquals(0, ((LucioraGpuTextureView) arrayView).handle());
                    assertEquals(OptionalDouble.of(0), baseOnly.getMaxLod());
                    assertEquals(FilterMode.NEAREST, sampler.getMagFilter());
                    assertEquals(AddressMode.REPEAT, sampler.getAddressModeV());
                    assertThrows(IllegalArgumentException.class, () -> gpu.createSampler(AddressMode.REPEAT, AddressMode.REPEAT,
                            FilterMode.LINEAR, FilterMode.LINEAR, 1, OptionalDouble.of(-Double.MIN_VALUE)));
                }
                try (var main = gpu.createAtlasTexture("", 15, 32, 32, 2)) {
                    assertTrue(main.managed());
                }
                var texture = (LucioraGpuTexture) gpu.createTexture("", 7, GpuFormat.R8_UNORM, 3, 2, 1, 1);
                assertThrows(IndexOutOfBoundsException.class, () -> gpu.createTextureView(texture, 0, 2));
                var view = (LucioraGpuTextureView) gpu.createTextureView(texture);
                assertThrows(IllegalArgumentException.class, () -> device.createTextureView(texture));
                var bytes = ByteBuffer.allocateDirect(50);
                for (int i = 0; i < 50; i++) bytes.put(i, (byte) i);
                bytes.position(3).limit(44);
                try (var buffer = gpu.createBuffer(null, GpuBuffer.USAGE_COPY_SRC, bytes)) {
                    assertThrows(IndexOutOfBoundsException.class, () -> encoder.copyBufferToTexture(buffer.slice(5, 18), 2, 1, 7, 4, texture, 0, 0, 3, 2, 0, 0));
                    encoder.copyBufferToTexture(buffer.slice(5, 19), 2, 1, 7, 4, texture, 0, 0, 3, 2, 0, 0);
                }
                encoder.writeToTexture(texture, bytes, 0, 0, 1, 0, 1, 1);
                assertEquals(3, bytes.position());
                var dst = ByteBuffer.allocateDirect(6);
                view.readback(0, 0, 0, 0, 3, 2, dst);
                assertEquals(ByteBuffer.wrap(new byte[]{17, 3, 19, 24, 25, 26}), dst);
                try (var transfer = gpu.createBuffer(null, GpuBuffer.USAGE_COPY_SRC | GpuBuffer.USAGE_COPY_DST, 8)) {
                    encoder.writeToBuffer(transfer.slice(3, 1), ByteBuffer.wrap(new byte[]{69}));
                    encoder.copyBufferToTexture(transfer.slice(3, 1), 0, 0, 1, 1, texture, 0, 1, 1, 1, 0, 0);
                }
                var source = new byte[]{0, 70, 71, 0};
                var heap = ByteBuffer.wrap(source, 1, 2).asReadOnlyBuffer();
                assertThrows(IndexOutOfBoundsException.class, () -> encoder.writeToTexture(texture, heap, 0, 0, 0, 0, 3, 1));
                encoder.writeToTexture(texture, heap, 0, 0, 1, 1, 2, 1);
                assertEquals(1, heap.position());
                assertEquals(3, heap.limit());
                source[1] = 0;
                texture.close();
                texture.close();
                assertThrows(IllegalStateException.class, () -> gpu.createTextureView(texture));
                assertFalse(view.isClosed());
                view.readback(0, 0, 0, 0, 3, 2, dst);
                assertEquals(ByteBuffer.wrap(new byte[]{17, 3, 19, 69, 70, 71}), dst);
                view.close();
                view.close();
                try (var cube = (LucioraGpuTexture) gpu.createTexture("", 21, GpuFormat.RGBA8_UNORM, 2, 2, 6, 1)) {
                    for (int i = 0; i < 6; ++i) assertSame(cube.faceView(i), cube.faceView(i));
                }
                assertEquals(0, bridge.resources().resourceStats().textures());
                assertEquals(0, bridge.resources().resourceStats().views());
            }
        }
    }

    @Test
    void runtimeShutdownInvalidatesUnreleasedResourcesAndDisablesReadbackWithoutValidation() throws Exception {
        assumeTrue(System.getProperty("os.name").startsWith("Windows"));
        var dst = ByteBuffer.allocateDirect(4);
        LucioraGpuTexture texture;
        LucioraGpuTextureView view;
        try (var bridge = new NativeRuntime(dir)) {
            var info = bridge.open(0, Set.of(), GraphicsBackend.VULKAN);
            var gpu = new LucioraForwardingGpuDevice(GraphicsBackend.VULKAN, info, false, bridge, null, ignored -> {});
            texture = (LucioraGpuTexture) gpu.createTexture("", 5, GpuFormat.RGBA8_UNORM, 1, 1, 1, 1);
            view = (LucioraGpuTextureView) gpu.createTextureView(texture);
            gpu.createCommandEncoder().writeToTexture(texture, dst, 0, 0, 0, 0, 1, 1);
            bridge.resources().flushUploads();
            var failure = assertThrows(IllegalStateException.class, () -> view.readback(0, 0, 0, 0, 1, 1, dst));
            assertTrue(failure.getMessage().endsWith("runtime status 1"));
        }
        assertTrue(texture.isClosed());
        assertTrue(view.isClosed());
        assertThrows(IllegalStateException.class, () -> view.readback(0, 0, 0, 0, 1, 1, dst));
        texture.close();
        view.close();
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
