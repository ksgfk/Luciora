package dev.luciora.bridge;

import dev.luciora.diagnostics.LatencyCollector;
import java.lang.foreign.Arena;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.EnumSet;
import java.util.Set;
import org.junit.jupiter.api.Test;
import org.junit.jupiter.api.io.TempDir;

import static java.lang.foreign.ValueLayout.JAVA_INT;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assumptions.assumeTrue;

class RuntimeBridgeTest {
    @Test
    void sizes() {
        assertEquals(128, RuntimeLayouts.DESC.byteSize());
        assertEquals(24, RuntimeLayouts.QUEUE.byteSize());
        assertEquals(112, RuntimeLayouts.SAMPLE.byteSize());
    }

    @Test
    void borrowFlagsEncodeToExpectedBitmask() {
        try (Arena arena = Arena.ofConfined()) {
            var none = new RuntimeLayouts.Device(0, 0, 0, 0, new RuntimeLayouts.Queue[0],
                    Set.of(), Set.of(), Set.of(), new boolean[12]);
            assertEquals(0, RuntimeLayouts.encode(arena, none).get(JAVA_INT, 76));

            var all = new RuntimeLayouts.Device(0, 0, 0, 0, new RuntimeLayouts.Queue[0],
                    Set.of(), Set.of(), EnumSet.allOf(RuntimeLayouts.BorrowFlag.class), new boolean[12]);
            assertEquals(0b111, RuntimeLayouts.encode(arena, all).get(JAVA_INT, 76));

            var rhiOnly = new RuntimeLayouts.Device(0, 0, 0, 0, new RuntimeLayouts.Queue[0],
                    Set.of(), Set.of(), EnumSet.of(RuntimeLayouts.BorrowFlag.RHI_VALIDATION), new boolean[12]);
            assertEquals(0b010, RuntimeLayouts.encode(arena, rhiOnly).get(JAVA_INT, 76));
        }
    }

    @Test
    void allSevenBindingsRejectInvalidInput(@TempDir Path tempDir) throws Exception {
        assumeTrue(Files.isRegularFile(Path.of(System.getProperty("luciora.runtime", ""))));
        try (RuntimeBridge bridge = new RuntimeBridge(tempDir)) {
            assertEquals(2, bridge.open(new RuntimeLayouts.Device(0, 0, 0, 0, new RuntimeLayouts.Queue[0],
                    Set.of(), Set.of(), Set.of(), new boolean[12])));
            assertFalse(bridge.available());
            assertEquals(2, bridge.sleep(0, 0));
            assertEquals(2, bridge.mode(0, false, false, 0));
            assertEquals(2, bridge.mark(0, 0, LatencyDriver.Marker.INPUT_SAMPLE));
            assertEquals(2, bridge.collect(0, 0, new LatencyCollector()));
        }
    }
}
