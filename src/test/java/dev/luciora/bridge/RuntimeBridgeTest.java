package dev.luciora.bridge;

import dev.luciora.diagnostics.LatencyCollector;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Set;
import org.junit.jupiter.api.Test;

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
    void allSevenBindingsRejectInvalidInput() throws Exception {
        assumeTrue(Files.isRegularFile(Path.of(System.getProperty("luciora.runtime", ""))));
        try (RuntimeBridge bridge = new RuntimeBridge()) {
            assertEquals(2, bridge.open(new RuntimeLayouts.Device(0, 0, 0, 0, new RuntimeLayouts.Queue[0],
                    Set.of(), Set.of(), 0, new boolean[12])));
            assertFalse(bridge.available());
            assertEquals(2, bridge.sleep(0, 0));
            assertEquals(2, bridge.mode(0, false, false, 0));
            assertEquals(2, bridge.mark(0, 0, LatencyDriver.Marker.INPUT_SAMPLE));
            assertEquals(2, bridge.collect(0, 0, new LatencyCollector()));
        }
    }
}
