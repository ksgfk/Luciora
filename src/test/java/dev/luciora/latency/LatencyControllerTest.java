package dev.luciora.latency;

import dev.luciora.bridge.LatencyDriver;
import dev.luciora.bridge.LatencyDriver.LowLatencyMode;
import dev.luciora.bridge.LatencyDriver.Marker;
import dev.luciora.bridge.LatencyDriver.Pacing;
import dev.luciora.config.LucioraConfig;
import dev.luciora.config.ReflexMode;
import java.util.ArrayList;
import java.util.List;
import org.junit.jupiter.api.Test;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

class LatencyControllerTest {
    private static final class FakeDriver implements LatencyDriver {
        record ModeCall(long surface, LowLatencyMode mode, int intervalUs, boolean vsync) {}

        final List<ModeCall> modeCalls = new ArrayList<>();
        final List<Long> timeouts = new ArrayList<>();
        final List<Marker> markers = new ArrayList<>();
        int modeStatus = OK;
        int collects;
        int cancellations;

        @Override public void cancelFrame(long surface) { cancellations++; }

        @Override
        public BeginResult beginFrame(long surface, Pacing pacing) {
            modeCalls.add(new ModeCall(surface, pacing.reflexMode(), pacing.minimumIntervalUs(), pacing.vsync()));
            timeouts.add(pacing.waitTimeoutMs());
            return new BeginResult(modeStatus, 100L + modeCalls.size(), modeStatus == OK && pacing.minimumIntervalUs() > 0);
        }

        @Override
        public int mark(long chain, long frame, Marker marker) {
            markers.add(marker);
            return OK;
        }

        @Override
        public int collect(long chain, long generation, TimingSink collector) {
            collects++;
            return OK;
        }
    }

    @Test
    void reportsRuntimeAndDriverSupportWithoutChangingPreferences() {
        var config = new LucioraConfig();
        config.reflex().setMode(ReflexMode.ON_BOOST);
        var controller = new LatencyController(config);
        var driver = new FakeDriver();
        assertEquals(LatencyController.Status.NOT_READY, controller.status());
        assertFalse(controller.canChangeMode());
        controller.onRuntimeUnavailable(LatencyDriver.INVALID_ARGUMENT);
        assertEquals(LatencyController.Status.RUNTIME_UNAVAILABLE, controller.status());
        assertEquals(LatencyDriver.INVALID_ARGUMENT, controller.failureStatus());
        controller.onDeviceUnsupported(driver);
        assertEquals(LatencyController.Status.UNSUPPORTED, controller.status());
        assertTrue(controller.canAttach());
        assertFalse(controller.isSupported());
        assertEquals(ReflexMode.OFF, controller.displayedMode());
        assertEquals(ReflexMode.ON_BOOST, config.reflex().mode());

        controller.onDeviceReady(driver);
        assertEquals(LatencyController.Status.NO_SWAPCHAIN, controller.status());
        assertTrue(controller.canChangeMode());
        assertEquals(ReflexMode.ON_BOOST, controller.displayedMode());
        controller.attach(31L);
        assertEquals(LatencyController.Status.READY, controller.status());
        assertTrue(controller.canChangeMode());
        assertEquals(ReflexMode.ON_BOOST, controller.displayedMode());
        controller.onDeviceClosing();
        assertEquals(LatencyController.Status.NOT_READY, controller.status());
    }

    @Test
    void driverErrorRecoversOnNewSwapchainButDeviceLossDoesNot() {
        var config = new LucioraConfig();
        config.reflex().setMode(ReflexMode.ON);
        var controller = new LatencyController(config);
        var driver = new FakeDriver();
        controller.onDeviceReady(driver);
        controller.attach(1L);
        driver.modeStatus = LatencyDriver.ERROR;
        controller.begin(false, false, true, 120, false, true);
        assertEquals(LatencyController.Status.DRIVER_ERROR, controller.status());
        assertEquals(LatencyDriver.ERROR, controller.failureStatus());
        assertFalse(controller.canChangeMode());
        controller.detach(1L);
        controller.attach(2L);
        assertEquals(LatencyController.Status.READY, controller.status());
        assertEquals(LatencyDriver.OK, controller.failureStatus());
        driver.modeStatus = LatencyDriver.DEVICE_LOST;
        controller.begin(false, false, true, 120, false, true);
        assertEquals(LatencyController.Status.DEVICE_LOST, controller.status());
        assertFalse(controller.isSupported());
        assertEquals(ReflexMode.OFF, controller.displayedMode());
        assertEquals(ReflexMode.ON, config.reflex().mode());
        controller.detach(2L);
        assertFalse(controller.canAttach());
        assertEquals(LatencyController.Status.DEVICE_LOST, controller.status());
    }

    @Test
    void throttlingResolvesExpectedMode() {
        var config = new LucioraConfig();
        FakeDriver driver = new FakeDriver();
        LatencyController controller = new LatencyController(config);
        controller.onDeviceReady(driver);
        controller.attach(100L);

        // Unthrottled ON_BOOST stays ON_BOOST.
        config.reflex().setMode(ReflexMode.ON_BOOST);
        controller.begin(false, false, true, 120, false, true);
        assertEquals(ReflexMode.ON_BOOST, controller.frames().applied());
        controller.frames().cancel();

        // Losing focus need not trigger the vanilla AFK limiter.
        controller.begin(false, false, false, 120, false, true);
        assertEquals(ReflexMode.ON, controller.frames().applied());
        assertEquals(ReflexMode.ON_BOOST, config.reflex().mode());
        controller.frames().cancel();

        // Any throttle reason downgrades ON_BOOST to ON.
        controller.begin(true, false, true, 60, true, true);
        assertEquals(ReflexMode.ON, controller.frames().applied());
        assertTrue(controller.frames().pacing().vsync());
        controller.frames().cancel();

        controller.begin(true, true, false, 10, false, true);
        assertEquals(ReflexMode.OFF, controller.frames().applied());
    }

    @Test
    void pollHookOrderingMatchesNormalAndEarlyReturnPaths() {
        LatencyController controller = new LatencyController(new LucioraConfig());
        List<String> events = new ArrayList<>();
        controller.setPollHook(new LatencyController.PollHook() {
            @Override
            public void beforePoll() {
                events.add("before");
            }

            @Override
            public void afterBegin() {
                events.add("afterBegin");
            }

            @Override
            public void afterPoll() {
                events.add("after");
            }
        });

        // Non-normal polls bypass the hook entirely.
        controller.poll(false, () -> true);
        assertTrue(events.isEmpty());

        // Normal poll before device ready skips afterBegin, still calls afterPoll.
        controller.poll(true, () -> {
            events.add("source");
            return true;
        });
        assertEquals(List.of("before", "after"), events);

        events.clear();
        controller.onDeviceReady(new FakeDriver());
        controller.attach(7L);

        // Acquired surface (source returns false) skips afterBegin.
        controller.poll(true, () -> {
            events.add("acquired");
            return false;
        });
        assertEquals(List.of("before", "acquired", "after"), events);

        // Normal poll executes all three hook callbacks in order.
        events.clear();
        controller.poll(true, () -> {
            controller.begin(false, false, true, 60, false, true);
            events.add("begin");
            return true;
        });
        assertEquals(List.of("before", "begin", "afterBegin", "after"), events);

        // Exception inside poll still invokes afterPoll via finally.
        events.clear();
        assertThrows(IllegalStateException.class, () -> controller.poll(true, () -> {
            throw new IllegalStateException("boom");
        }));
        assertEquals(List.of("before", "after"), events);

        // Resetting hook to null restores NOOP.
        events.clear();
        controller.setPollHook(null);
        controller.poll(true, () -> true);
        assertTrue(events.isEmpty());
    }

    @Test
    void deviceShutdownDetachesWithoutReconfiguringTheSession() {
        var config = new LucioraConfig();
        config.reflex().setMode(ReflexMode.ON);
        FakeDriver driver = new FakeDriver();
        LatencyController controller = new LatencyController(config);

        assertFalse(controller.canAttach());
        assertThrows(IllegalStateException.class, () -> controller.attach(55L));

        controller.onDeviceReady(driver);
        assertNotNull(controller.frames());
        assertTrue(controller.canAttach());

        controller.attach(55L);
        assertFalse(controller.canAttach());
        assertTrue(controller.frames().attached());
        assertEquals(55L, controller.frames().surface());

        controller.begin(false, false, true, 60, true, true);
        // Mismatched or zero handles must not detach the active swapchain.
        controller.detach(0L);
        controller.detach(99L);
        assertTrue(controller.frames().attached());

        controller.onDeviceClosing();
        assertNull(controller.frames());
        assertFalse(controller.canAttach());
        assertEquals(List.of(new FakeDriver.ModeCall(55L, LowLatencyMode.REFLEX_ON, 16667, true)), driver.modeCalls);
        assertEquals(1, driver.cancellations);
    }

    @Test
    void fallbackRecoversWithoutReattaching() {
        var config = new LucioraConfig();
        config.reflex().setMode(ReflexMode.ON);
        FakeDriver driver = new FakeDriver();
        LatencyController controller = new LatencyController(config);
        controller.onDeviceReady(driver);
        controller.attach(55L);
        var frames = controller.frames();
        controller.begin(false, false, true, 60, false, true);
        assertEquals(101, frames.endSimulation());
        frames.onPresent(55L, true, true);
        assertTrue(frames.fallback());
        assertFalse(frames.skipLimiter(60));
        assertEquals(LatencyController.Status.NO_SWAPCHAIN, controller.status());
        assertTrue(controller.canChangeMode());
        frames.begin(ReflexMode.ON_BOOST, 60, false, true);
        assertEquals(102, frames.endSimulation());
        frames.onPresent(55L, true, false);
        assertEquals(LatencyController.Status.READY, controller.status());
        assertEquals(1, frames.generation());
    }

    @Test
    void clickHonorsFlashSettingAndMarksSimulatingFrame() {
        var config = new LucioraConfig();
        FakeDriver driver = new FakeDriver();
        LatencyController controller = new LatencyController(config);
        controller.onDeviceReady(driver);
        controller.attach(12L);
        controller.begin(false, false, true, 60, false, true);

        controller.click();
        assertFalse(controller.flashing());
        assertTrue(driver.markers.contains(Marker.TRIGGER_FLASH));

        config.reflex().setFlash(true);
        controller.click();
        assertTrue(controller.flashing());
    }

    @Test
    void unsupportedDeviceTracksPclFramesWithoutCollectingReflexSamples() {
        var config = new LucioraConfig();
        config.reflex().setMode(ReflexMode.ON_BOOST);
        var driver = new FakeDriver();
        var controller = new LatencyController(config);
        controller.onDeviceUnsupported(driver);
        assertEquals(LatencyController.Status.UNSUPPORTED, controller.status());
        assertFalse(controller.isSupported());
        assertFalse(controller.canChangeMode());
        assertEquals(ReflexMode.OFF, controller.displayedMode());
        assertEquals(ReflexMode.ON_BOOST, config.reflex().mode());
        assertTrue(controller.canAttach());

        controller.attach(44L);
        var frames = controller.frames();
        assertNotNull(frames);
        assertTrue(frames.attached());
        assertTrue(frames.active());
        assertEquals(LatencyController.Status.UNSUPPORTED, controller.status());
        assertFalse(controller.isSupported());
        assertFalse(controller.canChangeMode());
        assertEquals(ReflexMode.OFF, controller.displayedMode());

        controller.begin(false, false, true, 60, true, true);
        assertEquals(List.of(new FakeDriver.ModeCall(44L, LowLatencyMode.DISABLED, 0, true)), driver.modeCalls);
        assertEquals(List.of(50L), driver.timeouts);
        assertNull(frames.applied());
        assertEquals(new Pacing(LowLatencyMode.DISABLED, 0, true, 50L), frames.pacing());
        controller.click();
        assertEquals(101L, frames.endSimulation());
        assertEquals(List.of(Marker.SIMULATION_START, Marker.INPUT_SAMPLE, Marker.TRIGGER_FLASH, Marker.SIMULATION_END), driver.markers);
        frames.onPresent(44L, true, true);
        assertFalse(frames.inFrame());
        assertNull(frames.pacing());
        assertFalse(frames.fallback());
        assertFalse(frames.skipLimiter(60));
        assertEquals(0L, frames.samples().newest());
        assertNull(frames.samples().get(101L));

        for (int i = 0; i < 8; i++) {
            controller.begin(false, false, true, 60, false, true);
            assertEquals(102L + i, frames.endSimulation());
            frames.onPresent(44L, true, false);
        }
        assertEquals(0, driver.collects);
        assertEquals(0L, frames.samples().newest());
        assertNull(frames.applied());
        assertEquals(LatencyController.Status.UNSUPPORTED, controller.status());
        assertFalse(controller.isSupported());

        driver.modeStatus = LatencyDriver.DEVICE_LOST;
        controller.begin(false, false, true, 60, false, true);
        assertEquals(LatencyController.Status.DEVICE_LOST, controller.status());
        assertFalse(controller.isSupported());
        controller.detach(44L);
        assertFalse(controller.canAttach());
        assertEquals(LatencyController.Status.DEVICE_LOST, controller.status());
    }
}
