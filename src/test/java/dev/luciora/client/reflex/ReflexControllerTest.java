package dev.luciora.client.reflex;

import com.mojang.blaze3d.platform.FramerateLimitTracker.FramerateThrottleReason;
import dev.luciora.bridge.LatencyDriver;
import dev.luciora.bridge.LatencyDriver.Marker;
import dev.luciora.bridge.LatencyDriver.Pacing;
import dev.luciora.client.config.LucioraConfig;
import dev.luciora.diagnostics.LatencyCollector;
import java.util.ArrayList;
import java.util.List;
import net.minecraft.client.Minecraft;
import org.junit.jupiter.api.Test;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNotNull;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertThrows;
import static org.junit.jupiter.api.Assertions.assertTrue;

class ReflexControllerTest {
    private static final class FakeDriver implements LatencyDriver {
        record ModeCall(long surface, int mode, int intervalUs, boolean vsync) {}

        final List<ModeCall> modeCalls = new ArrayList<>();
        final List<Long> timeouts = new ArrayList<>();
        final List<Marker> markers = new ArrayList<>();
        int modeStatus = OK;
        int collects;

        @Override
        public BeginResult beginFrame(long surface, Pacing pacing) {
            modeCalls.add(new ModeCall(surface, pacing.reflexMode(), pacing.minimumIntervalUs(), pacing.vsync()));
            timeouts.add(pacing.waitTimeoutMs());
            return new BeginResult(modeStatus, 100L + modeCalls.size(), modeStatus == OK && pacing.reflexMode() > 1);
        }

        @Override
        public int mark(long chain, long frame, Marker marker) {
            markers.add(marker);
            return OK;
        }

        @Override
        public int collect(long chain, long generation, LatencyCollector collector) {
            collects++;
            return OK;
        }
    }

    @Test
    void reportsRuntimeAndDriverSupportWithoutChangingPreferences() {
        var config = new LucioraConfig();
        config.reflex().setMode(ReflexMode.ON_BOOST);
        var controller = new ReflexController(config);
        var driver = new FakeDriver();
        assertEquals(ReflexController.Status.NOT_READY, controller.status());
        assertFalse(controller.canChangeMode());
        controller.onRuntimeUnavailable(LatencyDriver.INVALID_ARGUMENT);
        assertEquals(ReflexController.Status.RUNTIME_UNAVAILABLE, controller.status());
        assertEquals(LatencyDriver.INVALID_ARGUMENT, controller.failureStatus());
        controller.onDeviceUnsupported();
        assertEquals(ReflexController.Status.UNSUPPORTED, controller.status());
        assertFalse(controller.canAttach());
        assertFalse(controller.isSupported());
        assertEquals(ReflexMode.OFF, controller.displayedMode());
        assertEquals(ReflexMode.ON_BOOST, config.reflex().mode());

        controller.onDeviceReady(driver);
        assertEquals(ReflexController.Status.NO_SWAPCHAIN, controller.status());
        assertTrue(controller.canChangeMode());
        assertFalse(controller.canStartBenchmark(true));
        assertEquals(ReflexMode.ON_BOOST, controller.displayedMode());
        controller.attach(31L);
        assertEquals(ReflexController.Status.READY, controller.status());
        assertFalse(controller.canStartBenchmark(false));
        assertTrue(controller.canStartBenchmark(true));
        controller.benchmarks().start(controller.frames(), 120, false, 800, 600);
        assertEquals(ReflexController.Status.BENCHMARK, controller.status());
        assertFalse(controller.canChangeMode());
        assertFalse(controller.canStartBenchmark(true));
        assertEquals(ReflexMode.OFF, controller.displayedMode());
        controller.benchmarks().cancel("user");
        assertTrue(controller.canChangeMode());
        assertEquals(ReflexMode.ON_BOOST, controller.displayedMode());
        controller.onDeviceClosing();
        assertEquals(ReflexController.Status.NOT_READY, controller.status());
    }

    @Test
    void driverErrorRecoversOnNewSwapchainButDeviceLossDoesNot() {
        var config = new LucioraConfig();
        config.reflex().setMode(ReflexMode.ON);
        var controller = new ReflexController(config);
        var driver = new FakeDriver();
        controller.onDeviceReady(driver);
        controller.attach(1L);
        driver.modeStatus = LatencyDriver.ERROR;
        controller.begin(FramerateThrottleReason.NONE, false, true, 120, false, true, null);
        assertEquals(ReflexController.Status.DRIVER_ERROR, controller.status());
        assertEquals(LatencyDriver.ERROR, controller.failureStatus());
        assertFalse(controller.canChangeMode());
        assertFalse(controller.canStartBenchmark(true));
        controller.detach(1L);
        controller.attach(2L);
        assertEquals(ReflexController.Status.READY, controller.status());
        assertEquals(LatencyDriver.OK, controller.failureStatus());
        driver.modeStatus = LatencyDriver.DEVICE_LOST;
        controller.begin(FramerateThrottleReason.NONE, false, true, 120, false, true, null);
        assertEquals(ReflexController.Status.DEVICE_LOST, controller.status());
        assertFalse(controller.isSupported());
        assertEquals(ReflexMode.OFF, controller.displayedMode());
        assertEquals(ReflexMode.ON, config.reflex().mode());
        controller.detach(2L);
        assertFalse(controller.canAttach());
        assertEquals(ReflexController.Status.DEVICE_LOST, controller.status());
    }

    @Test
    void throttleAndBenchmarkPriorityResolveExpectedMode() {
        var config = new LucioraConfig();
        FakeDriver driver = new FakeDriver();
        ReflexController controller = new ReflexController(config);
        controller.onDeviceReady(driver);
        controller.attach(100L);

        // Unthrottled ON_BOOST stays ON_BOOST.
        config.reflex().setMode(ReflexMode.ON_BOOST);
        controller.begin(FramerateThrottleReason.NONE, false, true, 120, false, true, null);
        assertEquals(ReflexMode.ON_BOOST, controller.frames().applied());
        controller.frames().cancel();

        // Losing focus need not trigger the vanilla AFK limiter.
        controller.begin(FramerateThrottleReason.NONE, false, false, 120, false, true, null);
        assertEquals(ReflexMode.ON, controller.frames().applied());
        assertEquals(ReflexMode.ON_BOOST, config.reflex().mode());
        controller.frames().cancel();

        // Any throttle reason downgrades ON_BOOST to ON.
        controller.begin(FramerateThrottleReason.OUT_OF_LEVEL_MENU, false, true, 60, true, true, null);
        assertEquals(ReflexMode.ON, controller.frames().applied());
        assertTrue(controller.frames().pacing().vsync());
        controller.frames().cancel();

        // Active benchmark overrides config mode and throttle downgrade.
        config.reflex().setMode(ReflexMode.OFF);
        controller.begin(FramerateThrottleReason.OUT_OF_LEVEL_MENU, false, true, 120, false, true, ReflexMode.ON_BOOST);
        assertEquals(ReflexMode.ON_BOOST, controller.frames().applied());
        controller.frames().cancel();

        // Heavy throttling always forces OFF, even over an active benchmark.
        controller.begin(FramerateThrottleReason.WINDOW_ICONIFIED, true, false, 10, false, true, ReflexMode.ON_BOOST);
        assertEquals(ReflexMode.OFF, controller.frames().applied());
    }

    @Test
    void pollHookOrderingMatchesNormalAndEarlyReturnPaths() {
        ReflexController controller = new ReflexController(new LucioraConfig());
        List<String> events = new ArrayList<>();
        controller.setPollHook(new ReflexController.PollHook() {
            @Override
            public void beforePoll(Minecraft minecraft) {
                events.add("before");
            }

            @Override
            public void afterBegin(Minecraft minecraft) {
                events.add("afterBegin");
            }

            @Override
            public void afterPoll(Minecraft minecraft) {
                events.add("after");
            }
        });

        // Non-normal polls bypass the hook entirely.
        controller.poll(null, false, (c, mc) -> true);
        assertTrue(events.isEmpty());

        // Normal poll before device ready skips afterBegin, still calls afterPoll.
        controller.poll(null, true, (c, mc) -> {
            events.add("source");
            return true;
        });
        assertEquals(List.of("before", "after"), events);

        events.clear();
        controller.onDeviceReady(new FakeDriver());
        controller.attach(7L);

        // Acquired surface (source returns false) skips afterBegin.
        controller.poll(null, true, (c, mc) -> {
            events.add("acquired");
            return false;
        });
        assertEquals(List.of("before", "acquired", "after"), events);

        // Normal poll executes all three hook callbacks in order.
        events.clear();
        controller.poll(null, true, (c, mc) -> {
            c.begin(FramerateThrottleReason.NONE, false, true, 60, false, true, null);
            events.add("begin");
            return true;
        });
        assertEquals(List.of("before", "begin", "afterBegin", "after"), events);

        // Exception inside poll still invokes afterPoll via finally.
        events.clear();
        assertThrows(IllegalStateException.class, () -> controller.poll(null, true, (c, mc) -> {
            throw new IllegalStateException("boom");
        }));
        assertEquals(List.of("before", "after"), events);

        // Resetting hook to null restores NOOP.
        events.clear();
        controller.setPollHook(null);
        controller.poll(null, true, (c, mc) -> true);
        assertTrue(events.isEmpty());
    }

    @Test
    void deviceShutdownDetachesWithoutReconfiguringTheSession() {
        var config = new LucioraConfig();
        config.reflex().setMode(ReflexMode.ON);
        FakeDriver driver = new FakeDriver();
        ReflexController controller = new ReflexController(config);

        assertFalse(controller.canAttach());
        assertThrows(IllegalStateException.class, () -> controller.attach(55L));

        controller.onDeviceReady(driver);
        assertNotNull(controller.frames());
        assertTrue(controller.canAttach());

        controller.attach(55L);
        assertFalse(controller.canAttach());
        assertTrue(controller.frames().attached());
        assertEquals(55L, controller.frames().surface());

        controller.begin(FramerateThrottleReason.NONE, false, true, 60, true, true, null);
        // Mismatched or zero handles must not detach the active swapchain.
        controller.detach(0L);
        controller.detach(99L);
        assertTrue(controller.frames().attached());

        controller.onDeviceClosing();
        assertNull(controller.frames());
        assertFalse(controller.canAttach());
        assertEquals(List.of(new FakeDriver.ModeCall(55L, 2, 16667, true)), driver.modeCalls);
    }

    @Test
    void fallbackCancelsBenchmarkAndRecoversWithoutReattaching() {
        var config = new LucioraConfig();
        config.reflex().setMode(ReflexMode.ON);
        FakeDriver driver = new FakeDriver();
        ReflexController controller = new ReflexController(config);
        controller.onDeviceReady(driver);
        controller.attach(55L);
        var frames = controller.frames();
        controller.benchmarks().start(frames, 60, false, 800, 600);
        controller.begin(FramerateThrottleReason.NONE, false, true, 60, false, true, null);
        assertEquals(101, frames.endSimulation());
        frames.onPresent(55L, true, true);
        assertTrue(frames.fallback());
        assertFalse(frames.skipLimiter(60));
        assertFalse(controller.benchmarks().active());
        assertEquals(ReflexController.Status.NO_SWAPCHAIN, controller.status());
        assertTrue(controller.canChangeMode());
        assertFalse(controller.canStartBenchmark(true));
        assertThrows(IllegalStateException.class, () -> controller.benchmarks().start(frames, 60, false, 800, 600));
        frames.begin(ReflexMode.ON_BOOST, 60, false, true);
        assertEquals(102, frames.endSimulation());
        frames.onPresent(55L, true, false);
        assertEquals(ReflexController.Status.READY, controller.status());
        assertTrue(controller.canStartBenchmark(true));
        assertEquals(1, frames.generation());
    }

    @Test
    void clickHonorsFlashSettingAndMarksSimulatingFrame() {
        var config = new LucioraConfig();
        FakeDriver driver = new FakeDriver();
        ReflexController controller = new ReflexController(config);
        controller.onDeviceReady(driver);
        controller.attach(12L);
        controller.begin(FramerateThrottleReason.NONE, false, true, 60, false, true, null);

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
        var controller = new ReflexController(config);
        controller.onDeviceUnsupported(driver);
        assertEquals(ReflexController.Status.UNSUPPORTED, controller.status());
        assertFalse(controller.isSupported());
        assertFalse(controller.canChangeMode());
        assertEquals(ReflexMode.OFF, controller.displayedMode());
        assertEquals(ReflexMode.ON_BOOST, config.reflex().mode());
        assertFalse(controller.canStartBenchmark(true));
        assertTrue(controller.canAttach());

        controller.attach(44L);
        var frames = controller.frames();
        assertNotNull(frames);
        assertTrue(frames.attached());
        assertTrue(frames.active());
        assertEquals(ReflexController.Status.UNSUPPORTED, controller.status());
        assertFalse(controller.isSupported());
        assertFalse(controller.canChangeMode());
        assertEquals(ReflexMode.OFF, controller.displayedMode());
        assertFalse(controller.canStartBenchmark(true));

        controller.begin(FramerateThrottleReason.NONE, false, true, 60, true, true, null);
        assertEquals(List.of(new FakeDriver.ModeCall(44L, 0, 0, true)), driver.modeCalls);
        assertEquals(List.of(50L), driver.timeouts);
        assertNull(frames.applied());
        assertEquals(new Pacing(0, 0, true, 50L), frames.pacing());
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
            controller.begin(FramerateThrottleReason.NONE, false, true, 60, false, true, null);
            assertEquals(102L + i, frames.endSimulation());
            frames.onPresent(44L, true, false);
        }
        assertEquals(0, driver.collects);
        assertEquals(0L, frames.samples().newest());
        assertNull(frames.applied());
        assertEquals(ReflexController.Status.UNSUPPORTED, controller.status());
        assertFalse(controller.isSupported());

        driver.modeStatus = LatencyDriver.DEVICE_LOST;
        controller.begin(FramerateThrottleReason.NONE, false, true, 60, false, true, null);
        assertEquals(ReflexController.Status.DEVICE_LOST, controller.status());
        assertFalse(controller.isSupported());
        controller.detach(44L);
        assertFalse(controller.canAttach());
        assertEquals(ReflexController.Status.DEVICE_LOST, controller.status());
    }
}
