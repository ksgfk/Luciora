package dev.luciora.bridge;

import dev.luciora.diagnostics.LatencyCollector;
import java.lang.foreign.Arena;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.EnumSet;
import java.util.Set;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_FLOAT;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;
import static org.junit.jupiter.api.Assumptions.assumeTrue;

class RuntimeBridgeTest {
    @Test
    void sizesAndFlags() {
        assertEquals(16, RuntimeLayouts.RUNTIME_DESC.byteSize());
        assertEquals(432, RuntimeLayouts.DEVICE_INFO.byteSize());
        assertEquals(24, RuntimeLayouts.PACING_DESC.byteSize());
        assertEquals(64, RuntimeLayouts.FRAME_DESC.byteSize());
        assertEquals(8, RuntimeLayouts.PRESENT_RESULT.byteSize());
        assertEquals(112, RuntimeLayouts.SAMPLE.byteSize());
        assertEquals(new LatencyDriver.Pacing(0, 0, true, 100L), LatencyDriver.Pacing.unpaced(true));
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
            var frame = arena.allocate(RuntimeLayouts.FRAME_DESC);
            frame.set(JAVA_INT, 28, 99);
            frame.set(JAVA_INT, 60, 99);
            RuntimeLayouts.writeFrame(frame, 21, new LatencyDriver.Pacing(2, 8334, true, 75L), 640, 480, 0.25f, 0.5f, 0.75f, 1, false);
            assertEquals(21, frame.get(JAVA_LONG, 0));
            assertEquals(75L, frame.get(JAVA_LONG, 8));
            assertEquals(2, frame.get(JAVA_INT, 16));
            assertEquals(8334, frame.get(JAVA_INT, 20));
            assertEquals(1, frame.get(JAVA_INT, 24));
            assertEquals(0, frame.get(JAVA_INT, 28));
            assertEquals(640, frame.get(JAVA_INT, 32));
            assertEquals(480, frame.get(JAVA_INT, 36));
            for (int i = 0; i < 4; ++i) assertEquals((i + 1) * 0.25f, frame.get(JAVA_FLOAT, 40 + 4L * i));
            assertEquals(0, frame.get(JAVA_INT, 56));
            assertEquals(0, frame.get(JAVA_INT, 60));
            RuntimeLayouts.writeFrame(frame, 0, LatencyDriver.Pacing.unpaced(false), 1, 1, 0, 0, 0, 1, true);
            assertEquals(100L, frame.get(JAVA_LONG, 8));
            assertEquals(0, frame.get(JAVA_INT, 16));
            assertEquals(0, frame.get(JAVA_INT, 20));
            assertEquals(0, frame.get(JAVA_INT, 24));
            assertEquals(1, frame.get(JAVA_INT, 56));
        }
    }

    @Test
    void allNineBindingsHandleInvalidInputAndNullDestruction(@TempDir Path tempDir) throws Exception {
        assumeTrue(System.getProperty("os.name").startsWith("Windows"));
        assumeTrue(Files.isRegularFile(Path.of(System.getProperty("luciora.runtime", ""))));
        try (RuntimeBridge bridge = new RuntimeBridge(tempDir)) {
            for (var backend : GraphicsBackend.values()) assertInvalid(() -> bridge.open(-1L, Set.of(), backend));
            assertInvalid(() -> bridge.createSurface(0));
            assertInvalid(() -> bridge.notifyHidden(0));
            assertEquals(new LatencyDriver.BeginResult(2, 0, false), bridge.beginFrame(0, null));
            assertEquals(new LatencyDriver.BeginResult(2, 0, false), bridge.beginFrame(0, new LatencyDriver.Pacing(1, 0, false, 50L)));
            assertThrows(IllegalArgumentException.class, () -> bridge.present(0, 0, null, 1, 1, 0, 0, 0, 1, false));
            assertInvalid(() -> bridge.present(0, 0, LatencyDriver.Pacing.unpaced(false), 1, 1, 0, 0, 0, 1, false));
            assertEquals(2, bridge.mark(0, 1, LatencyDriver.Marker.INPUT_SAMPLE));
            assertEquals(2, bridge.collect(0, 0, new LatencyCollector()));
            assertThrows(IllegalArgumentException.class, () -> bridge.destroySurface(42));
            bridge.destroySurface(0);
        }
    }

    private static void assertInvalid(Runnable operation) {
        assertTrue(assertThrows(IllegalStateException.class, operation::run).getMessage().endsWith("runtime status 2"));
    }
}
