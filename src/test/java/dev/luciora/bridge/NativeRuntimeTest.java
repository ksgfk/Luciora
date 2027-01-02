package dev.luciora.bridge;

import dev.luciora.bridge.LatencyDriver.LowLatencyMode;
import dev.luciora.bridge.ResourceLayouts.TextureKind;
import java.lang.foreign.Arena;
import java.nio.ByteBuffer;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.EnumSet;
import java.util.Set;
import java.util.concurrent.atomic.AtomicReference;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_BYTE;
import static java.lang.foreign.ValueLayout.JAVA_FLOAT;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.junit.jupiter.api.Assumptions.assumeTrue;

class NativeRuntimeTest {
    @Test
    void sizesAndFlags() {
        assertEquals(16, RuntimeLayouts.RUNTIME_DESC.byteSize());
        assertEquals(432, RuntimeLayouts.DEVICE_INFO.byteSize());
        assertEquals(24, SurfaceLayouts.PACING_DESC.byteSize());
        assertEquals(32, FrameLayouts.PRESENT_DESC.byteSize());
        assertEquals(48, UiLayouts.UI_FRAME_DESC.byteSize());
        assertEquals(8, FrameLayouts.PRESENT_RESULT.byteSize());
        assertEquals(112, SurfaceLayouts.SAMPLE.byteSize());
        assertEquals(24, ResourceLayouts.TEXTURE_DESC.byteSize());
        assertEquals(16, ResourceLayouts.VIEW_DESC.byteSize());
        assertEquals(24, ResourceLayouts.REGION.byteSize());
        assertEquals(48, AtlasLayouts.ATLAS_SPRITE.byteSize());
        assertEquals(24, UiLayouts.UI_VERTEX.byteSize());
        assertEquals(40, UiLayouts.UI_BATCH.byteSize());
        assertEquals(72, ResourceLayouts.RESOURCE_STATS.byteSize());
        assertEquals(new LatencyDriver.Pacing(LowLatencyMode.DISABLED, 0, true, 0L), LatencyDriver.Pacing.unpaced(true));
        assertFalse(LatencyDriver.Pacing.unpaced(false).vsync());
        try (Arena arena = Arena.ofConfined()) {
            assertEquals(0, RuntimeLayouts.encode(arena, 0, Set.of(), GraphicsBackend.VULKAN).get(JAVA_INT, 8));
            var dx = RuntimeLayouts.encode(arena, 0, Set.of(RuntimeLayouts.RuntimeFlag.VALIDATION), GraphicsBackend.D3D12);
            assertEquals(0, dx.get(ADDRESS, 0).address());
            assertEquals(1, dx.get(JAVA_INT, 8));
            assertEquals(1, dx.get(JAVA_INT, 12));
            var desc = RuntimeLayouts.encode(arena, 123, EnumSet.allOf(RuntimeLayouts.RuntimeFlag.class), GraphicsBackend.VULKAN);
            assertEquals(123, desc.get(ADDRESS, 0).address());
            assertEquals(3, desc.get(JAVA_INT, 8));
            assertEquals(0, desc.get(JAVA_INT, 12));
        }
    }

    @Test
    void decodesBoundedUtf8AndWritesFrameOffsets() {
        try (Arena arena = Arena.ofConfined()) {
            var info = arena.allocate(RuntimeLayouts.DEVICE_INFO);
            info.setString(0, "显卡");
            info.setString(256, "driver");
            info.set(JAVA_LONG, 384, 1L << 33);
            info.set(JAVA_LONG, 392, 1L << 34);
            for (int i = 0; i < 6; ++i) info.set(JAVA_INT, 400 + 4L * i, i + 1);
            info.set(JAVA_INT, 424, 1);
            assertEquals(new RuntimeLayouts.DeviceInfoData("显卡", "driver", 1L << 33, 1L << 34, 1, 2, 3, 4, 5, 6, true), RuntimeLayouts.decode(info));
            var frame = arena.allocate(UiLayouts.UI_FRAME_DESC);
            frame.fill((byte) 99);
            var ui = new UiLayouts.UiFrame(123, -25, 3, 1, arena.allocate(96), 4, arena.allocate(40), 1);
            UiLayouts.writeFrame(frame, ui);
            assertEquals(123, frame.get(JAVA_LONG, 0));
            assertEquals(-25, frame.get(JAVA_FLOAT, 8));
            assertEquals(3, frame.get(JAVA_INT, 12));
            assertEquals(1, frame.get(JAVA_INT, 16));
            assertEquals(4, frame.get(JAVA_INT, 20));
            assertEquals(ui.vertices().address(), frame.get(ADDRESS, 24).address());
            assertEquals(ui.batches().address(), frame.get(ADDRESS, 32).address());
            assertEquals(1, frame.get(JAVA_INT, 40));
            assertEquals(0, frame.get(JAVA_INT, 44));
            frame = arena.allocate(SurfaceLayouts.PACING_DESC).fill((byte) 99);
            SurfaceLayouts.writePacing(frame, new LatencyDriver.Pacing(LowLatencyMode.REFLEX_ON, 8334, true, 75L));
            assertEquals(75L, frame.get(JAVA_LONG, 0));
            assertEquals(2, frame.get(JAVA_INT, 8));
            assertEquals(8334, frame.get(JAVA_INT, 12));
            assertEquals(1, frame.get(JAVA_INT, 16));
            assertEquals(0, frame.get(JAVA_INT, 20));
            frame = arena.allocate(FrameLayouts.PRESENT_DESC).fill((byte) 99);
            FrameLayouts.writePresent(frame, 640, 480, 0.25f, 0.5f, 0.75f, 1, false);
            assertEquals(640, frame.get(JAVA_INT, 0));
            assertEquals(480, frame.get(JAVA_INT, 4));
            for (int i = 0; i < 4; ++i) assertEquals((i + 1) * 0.25f, frame.get(JAVA_FLOAT, 8 + 4L * i));
            assertEquals(0, frame.get(JAVA_INT, 24));
            assertEquals(0, frame.get(JAVA_INT, 28));
            FrameLayouts.writePresent(frame, 1, 1, 0, 0, 0, 1, true);
            assertEquals(1, frame.get(JAVA_INT, 24));
        }
    }

    @Test
    void uiDescriptorRejectsClosedStreamsBeforePassingPointersToNative() {
        try (var arena = Arena.ofConfined()) {
            var desc = arena.allocate(UiLayouts.UI_FRAME_DESC);
            UiLayouts.UiFrame ui;
            try (var streams = Arena.ofConfined()) {
                var vertices = UiLayouts.vertices(streams, 4);
                var batches = UiLayouts.batches(streams, 1);
                UiLayouts.writeBatch(batches, 0, 0, 0, 0, 20, 20, 0, 1, UiLayouts.Blend.INVERT, UiLayouts.GRAYSCALE);
                assertEquals(4, batches.get(JAVA_INT, 32));
                assertEquals(4, batches.get(JAVA_INT, 36));
                ui = new UiLayouts.UiFrame(0, 0, 0, 0, vertices, 4, batches, 1);
                UiLayouts.writeFrame(desc, ui);
            }
            assertThrows(IllegalStateException.class, () -> UiLayouts.writeFrame(desc, ui));
        }
    }

    @Test
    void decodesTimingRowsAndWritesAtlasSprites() {
        try (Arena arena = Arena.ofConfined()) {
            var reports = arena.allocate(SurfaceLayouts.SAMPLE, 2);
            for (int i = 0; i < 28; i++) reports.setAtIndex(JAVA_LONG, i, i);
            var rows = new ArrayList<LatencyDriver.Timing>();
            SurfaceLayouts.readTimings(reports, 2, 3, (generation, sample) -> {
                assertEquals(3, generation);
                rows.add(sample);
            });
            assertEquals(2, rows.size());
            assertEquals(new LatencyDriver.Timing(14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27), rows.getLast());
            var sprites = AtlasLayouts.allocate(arena, 2);
            AtlasLayouts.writeSprite(sprites, 1, 42, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10);
            assertEquals(42, sprites.get(ADDRESS, 48).address());
            for (int i = 0; i < 10; i++) assertEquals(i + 1, sprites.get(JAVA_INT, 56 + 4L * i));
        }
    }

    @Test
    void surfaceBindingsHandleInvalidInputAndNullDestruction(@TempDir Path tempDir) throws Exception {
        assumeTrue(System.getProperty("os.name").startsWith("Windows"));
        assumeTrue(Files.isRegularFile(Path.of(System.getProperty("luciora.runtime", ""))));
        try (NativeRuntime bridge = new NativeRuntime(tempDir)) {
            for (var backend : GraphicsBackend.values()) assertInvalid(() -> bridge.open(-1L, Set.of(), backend));
            var surface = bridge.surface();
            assertInvalid(() -> surface.createSurface(0));
            assertInvalid(() -> surface.notifyHidden(0));
            assertEquals(new LatencyDriver.BeginResult(2, 0, false), surface.beginFrame(0, null));
            assertEquals(new LatencyDriver.BeginResult(2, 0, false), surface.beginFrame(0, new LatencyDriver.Pacing(LowLatencyMode.REFLEX_OFF, 0, false, 50L)));
            assertThrows(IllegalStateException.class, () -> bridge.frames().submit(1, 1, 0, 0, 0, 1, false));
            assertInvalid(() -> bridge.frames().beginRedraw(0, false));
            bridge.frames().cancel();
            assertEquals(2, surface.mark(0, 1, LatencyDriver.Marker.INPUT_SAMPLE));
            assertEquals(2, surface.collect(0, 0, (generation, sample) -> {}));
            assertThrows(IllegalArgumentException.class, () -> surface.destroySurface(42));
            surface.destroySurface(0);
        }
    }

    @Test
    void validationReadbackAfterOwnerReleaseAndThreadConfinement(@TempDir Path tempDir) throws Exception {
        assumeTrue(System.getProperty("os.name").startsWith("Windows"));
        for (var backend : GraphicsBackend.values()) {
            try (var bridge = new NativeRuntime(tempDir); var arena = Arena.ofConfined()) {
                bridge.open(0, EnumSet.of(RuntimeLayouts.RuntimeFlag.VALIDATION), backend);
                var resources = bridge.resources();
                var failure = new AtomicReference<Throwable>();
                Thread.ofPlatform().start(() -> {
                    try { resources.flushUploads(); } catch (Throwable error) { failure.set(error); }
                }).join();
                assertTrue(failure.get() instanceof WrongThreadException);
                assertInvalid(() -> resources.createTexture(0, 4, 1, 1, false, TextureKind.IMAGE));
                long texture = resources.createTexture(4, 4, 1, 2, false, TextureKind.IMAGE);
                long view = resources.createTextureView(texture, 1, 1, 0, 1);
                assertTrue(texture != 0 && view != 0);
                var pixels = arena.allocate(16).fill((byte) 42);
                assertInvalid(() -> resources.uploadTexture(texture, 1, 0, 0, 0, 2, 2, pixels.asSlice(0, 15).asByteBuffer(), 8));
                assertThrows(IllegalArgumentException.class, () -> resources.uploadTexture(texture, 0, 0, 0, 0, 1, 1, ByteBuffer.allocate(4), 0));
                resources.uploadTexture(texture, 1, 0, 0, 0, 2, 2, ByteBuffer.wrap(pixels.toArray(JAVA_BYTE)), 8);
                resources.uploadTexture(texture, 1, 0, 0, 0, 2, 2, pixels.asByteBuffer(), 8);
                pixels.fill((byte) 0);
                resources.releaseTexture(texture);
                assertEquals(32, resources.resourceStats().pendingBytes());
                resources.flushUploads();
                assertInvalid(() -> resources.readTextureView(view, 0, 0, 0, 0, 1, 1, pixels.asByteBuffer()));
                resources.readTextureView(view, 1, 0, 0, 0, 2, 2, pixels.asByteBuffer());
                assertEquals(-1, pixels.mismatch(arena.allocate(16).fill((byte) 42)));
                var heap = ByteBuffer.allocate(20).position(2).put(18, (byte) 7);
                resources.readTextureView(view, 1, 0, 0, 0, 2, 2, heap);
                assertEquals(2, heap.position());
                assertEquals(-1, heap.slice(2, 16).mismatch(pixels.asByteBuffer()));
                assertEquals(7, heap.get(18));
                assertThrows(IllegalArgumentException.class, () -> resources.readTextureView(view, 1, 0, 0, 0, 2, 2, heap.asReadOnlyBuffer()));
                resources.releaseTextureView(view);
                assertEquals(0, resources.resourceStats().textures());
                assertEquals(0, resources.resourceStats().views());
            }
        }
    }

    private static void assertInvalid(Runnable operation) {
        assertTrue(assertThrows(IllegalStateException.class, operation::run).getMessage().endsWith("runtime status 2"));
    }
}
