package dev.luciora.client.reflex;

import dev.luciora.bridge.LatencyDriver;
import dev.luciora.bridge.LatencyDriver.Marker;
import dev.luciora.diagnostics.LatencyCollector;
import java.util.ArrayList;
import java.util.List;
import org.junit.jupiter.api.Test;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

class ReflexFrameControllerTest {
    private static final class Driver implements LatencyDriver {
        final List<Marker> markers = new ArrayList<>();
        int sleeps;
        int result;
        int modeStatus;
        int interval;
        int modeCalls;
        long lastFrame;
        long lastChain;

        @Override
        public int mode(long chain, boolean enabled, boolean boost, int intervalUs) {
            assertTrue(enabled || (!boost && intervalUs == 0));
            modeCalls++;
            interval = intervalUs;
            return modeStatus;
        }

        @Override
        public int sleep(long chain, long timeoutNs) {
            assertTrue(timeoutNs > interval * 1000L);
            sleeps++;
            return result;
        }

        @Override
        public int mark(long chain, long frame, Marker marker) {
            if (marker == Marker.SIMULATION_START) {
                assertTrue(frame > lastFrame);
                lastFrame = frame;
                lastChain = chain;
            }
            assertEquals(lastChain, chain);
            assertEquals(lastFrame, frame);
            markers.add(marker);
            return OK;
        }

        @Override
        public int collect(long chain, long generation, LatencyCollector collector) { return OK; }
    }

    private final Driver driver = new Driver();
    private final ReflexFrameController frames = new ReflexFrameController(driver);

    private void finish(long chain, boolean accepted) {
        frames.render(true);
        frames.submitted();
        frames.beforePresent(chain);
        frames.afterPresent(chain, accepted);
    }

    @Test
    void offStillMeasuresAndNestedEntryDoesNotReplaceToken() {
        frames.begin(ReflexMode.ON, 60, true);
        assertTrue(driver.markers.isEmpty());
        frames.attach(8);
        frames.begin(ReflexMode.OFF, 60, true);
        frames.begin(ReflexMode.ON, 60, false);
        frames.click();
        finish(8, true);
        assertEquals(List.of(Marker.SIMULATION_START, Marker.INPUT_SAMPLE, Marker.TRIGGER_FLASH, Marker.SIMULATION_END,
                Marker.RENDER_START, Marker.RENDER_END, Marker.PRESENT_START, Marker.PRESENT_END), driver.markers);
        assertEquals(0, driver.sleeps);
        assertFalse(frames.skipLimiter(60));
        frames.begin(ReflexMode.ON, 60, false);
        finish(8, true);
        assertEquals(2, driver.lastFrame);
        assertEquals(1, driver.sleeps);
        assertTrue(frames.skipLimiter(60));
        assertFalse(frames.skipLimiter(30));
        assertEquals(1, driver.markers.stream().filter(m -> m == Marker.INPUT_SAMPLE).count());
    }

    @Test
    void cancelDoesNotSleepTwiceAndRejectedPresentKeepsVanillaLimiter() {
        frames.attach(2);
        frames.begin(ReflexMode.ON, 30, true);
        frames.render(false);
        frames.begin(ReflexMode.ON, 30, true);
        finish(2, false);
        assertEquals(1, driver.sleeps);
        assertFalse(frames.skipLimiter(30));
        assertEquals(0, frames.samples().newest());
        frames.begin(ReflexMode.ON, 30, true);
        finish(2, true);
        assertEquals(1, driver.modeCalls);
        assertEquals(2, driver.sleeps);
        assertTrue(frames.skipLimiter(30));
    }

    @Test
    void timeoutRebuildAndReusedHandle() {
        frames.attach(6);
        driver.result = LatencyDriver.TIMEOUT;
        frames.begin(ReflexMode.ON_BOOST, 10, true);
        finish(6, true);
        assertFalse(frames.skipLimiter(10));
        assertEquals(1, frames.timeouts());
        frames.begin(ReflexMode.ON, 60, true);
        driver.modeStatus = LatencyDriver.ERROR;
        assertThrows(IllegalStateException.class, () -> frames.detach(6));
        driver.modeStatus = LatencyDriver.OK;
        frames.detach(6);
        frames.attach(6);
        int n = driver.markers.size();
        finish(6, true);
        assertEquals(n, driver.markers.size());
        assertEquals(2, frames.generation());
        driver.result = LatencyDriver.OK;
        frames.begin(ReflexMode.ON, 60, true);
        finish(6, true);
        assertTrue(frames.skipLimiter(60));
    }

    @Test
    void deviceLossStopsAllCalls() {
        frames.attach(42);
        driver.result = LatencyDriver.DEVICE_LOST;
        frames.begin(ReflexMode.ON, 260, true);
        frames.begin(ReflexMode.ON, 260, true);
        frames.detach(42);
        assertTrue(frames.lost());
        assertFalse(frames.active());
        assertEquals(1, driver.sleeps);
        assertEquals(1, driver.modeCalls);
        assertTrue(driver.markers.isEmpty());
    }

    @Test
    void intervalsRoundUpAndRespectUnlimited() {
        assertEquals(100000, ReflexFrameController.intervalUs(10));
        assertEquals(33334, ReflexFrameController.intervalUs(30));
        assertEquals(16667, ReflexFrameController.intervalUs(60));
        assertEquals(6945, ReflexFrameController.intervalUs(144));
        assertEquals(4167, ReflexFrameController.intervalUs(240));
        assertEquals(0, ReflexFrameController.intervalUs(260));
    }
}
