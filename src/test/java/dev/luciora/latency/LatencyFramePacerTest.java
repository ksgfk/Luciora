package dev.luciora.latency;

import dev.luciora.bridge.LatencyDriver;
import dev.luciora.bridge.LatencyDriver.LowLatencyMode;
import dev.luciora.bridge.LatencyDriver.Marker;
import dev.luciora.bridge.LatencyDriver.Pacing;
import dev.luciora.config.ReflexMode;
import dev.luciora.latency.LatencySample.Metric;
import java.util.ArrayList;
import java.util.List;
import org.junit.jupiter.api.Test;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertTrue;

class LatencyFramePacerTest {
    private static final class Driver implements LatencyDriver {
        final List<Marker> markers = new ArrayList<>();
        final List<LowLatencyMode> modes = new ArrayList<>();
        long id = 100;
        long handle;
        int status = OK;
        boolean paced = true;
        int collects;
        int cancellations;

        @Override public void cancelFrame(long surface) { cancellations++; }

        @Override
        public BeginResult beginFrame(long surface, Pacing pacing) {
            assertTrue(pacing.waitTimeoutMs() * 1000 > pacing.minimumIntervalUs());
            if (pacing.reflexMode() == LowLatencyMode.REFLEX_OFF) assertEquals(0, pacing.minimumIntervalUs());
            handle = surface;
            modes.add(pacing.reflexMode());
            id += 3;
            return new BeginResult(status, id, paced && pacing.reflexMode() != LowLatencyMode.REFLEX_OFF && status == OK);
        }

        @Override public int mark(long surface, long frame, Marker marker) {
            assertEquals(handle, surface);
            assertEquals(id, frame);
            markers.add(marker);
            return OK;
        }

        @Override public int collect(long surface, long generation, TimingSink collector) {
            assertEquals(handle, surface);
            assertEquals(id, ((LatencyCollector) collector).newest());
            collects++;
            return OK;
        }
    }

    private final Driver driver = new Driver();
    private final LatencyFramePacer frames = new LatencyFramePacer(driver);

    private void finish(boolean accepted) {
        Pacing locked = frames.pacing();
        assertNotNull(locked);
        assertEquals(driver.id, frames.endSimulation());
        assertEquals(locked, frames.pacing());
        assertEquals(0, frames.endSimulation());
        frames.onPresent(driver.handle, accepted, false);
        assertNull(frames.pacing());
    }

    @Test
    void offStillMeasuresAndNestedEntryDoesNotReplaceToken() {
        frames.begin(ReflexMode.ON, 60, false, true);
        assertTrue(driver.markers.isEmpty());
        frames.attach(8);
        frames.begin(ReflexMode.OFF, 60, true, true);
        frames.begin(ReflexMode.ON, 60, false, false);
        assertTrue(frames.pacing().vsync());
        frames.click();
        finish(true);
        assertEquals(List.of(Marker.SIMULATION_START, Marker.INPUT_SAMPLE, Marker.TRIGGER_FLASH, Marker.SIMULATION_END), driver.markers);
        assertEquals(103, frames.samples().newest());
        assertTrue(frames.samples().get(103).micros(Metric.SLEEP) >= 0);
        assertFalse(frames.lastPaced());
        assertFalse(frames.skipLimiter(60));
        frames.begin(ReflexMode.ON, 60, false, false);
        assertFalse(frames.pacing().vsync());
        finish(true);
        assertEquals(106, frames.samples().newest());
        assertTrue(frames.skipLimiter(60));
        assertFalse(frames.skipLimiter(30));
        frames.begin(ReflexMode.ON_BOOST, 60, false, false);
        assertTrue(frames.lastPaced());
        assertFalse(frames.skipLimiter(60));
        finish(true);
        assertEquals(List.of(LowLatencyMode.REFLEX_OFF, LowLatencyMode.REFLEX_ON, LowLatencyMode.REFLEX_BOOST), driver.modes);
        assertEquals(1, frames.generation());
        assertEquals(1, driver.markers.stream().filter(m -> m == Marker.INPUT_SAMPLE).count());
    }

    @Test
    void skippedTimeoutAndRejectedPresentationKeepMinecraftLimiter() {
        frames.attach(6);
        driver.paced = false;
        frames.begin(ReflexMode.ON, 60, false, true);
        finish(true);
        assertFalse(frames.skipLimiter(60));
        assertEquals(0, frames.timeouts());
        driver.paced = true;
        driver.status = LatencyDriver.TIMEOUT;
        frames.begin(ReflexMode.ON_BOOST, 10, false, true);
        finish(true);
        assertFalse(frames.skipLimiter(10));
        assertEquals(1, frames.timeouts());
        assertTrue(frames.active());
        driver.status = LatencyDriver.OK;
        frames.begin(ReflexMode.ON, 60, false, true);
        finish(false);
        assertFalse(frames.skipLimiter(60));
        assertEquals(106, frames.samples().newest());
        for (int i = 0; i < 6; i++) {
            frames.begin(ReflexMode.ON, 60, false, true);
            finish(true);
        }
        assertTrue(frames.skipLimiter(60));
        assertEquals(1, driver.collects);
        assertEquals(0, driver.cancellations);
    }

    @Test
    void reusedHandleCannotPresentAnOldFrame() {
        frames.attach(2);
        frames.begin(ReflexMode.ON, 30, true, true);
        frames.cancel();
        assertNull(frames.pacing());
        assertEquals(0, frames.endSimulation());
        frames.begin(ReflexMode.ON, 30, true, true);
        frames.endSimulation();
        frames.detach(2);
        assertNull(frames.pacing());
        frames.attach(2);
        frames.onPresent(2, true, false);
        assertFalse(frames.skipLimiter(30));
        assertEquals(0, frames.samples().newest());
        assertEquals(2, frames.generation());
    }

    @Test
    void deviceLossStopsAllCalls() {
        frames.attach(42);
        driver.status = LatencyDriver.DEVICE_LOST;
        frames.begin(ReflexMode.ON, 260, false, true);
        frames.begin(ReflexMode.ON, 260, false, true);
        frames.detach(42);
        assertTrue(frames.lost());
        assertFalse(frames.active());
        assertEquals(1, driver.modes.size());
        assertTrue(driver.markers.isEmpty());
    }

    @Test
    void intervalsRoundUpAndRespectUnlimited() {
        assertEquals(100000, LatencyFramePacer.intervalUs(10));
        assertEquals(33334, LatencyFramePacer.intervalUs(30));
        assertEquals(16667, LatencyFramePacer.intervalUs(60));
        assertEquals(6945, LatencyFramePacer.intervalUs(144));
        assertEquals(4167, LatencyFramePacer.intervalUs(240));
        assertEquals(0, LatencyFramePacer.intervalUs(260));
    }

    @Test
    void cancellationReleasesTheNativeSlotOnlyOnce() {
        frames.attach(101);
        frames.begin(ReflexMode.ON, 60, true, false);
        frames.cancel();
        frames.cancel();
        assertEquals(1, driver.cancellations);
        frames.begin(ReflexMode.ON, 60, true, false);
        frames.endSimulation();
        frames.detach(101);
        assertEquals(2, driver.cancellations);
    }
}
