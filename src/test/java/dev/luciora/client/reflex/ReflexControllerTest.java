package dev.luciora.client.reflex;

import com.mojang.blaze3d.platform.FramerateLimitTracker.FramerateThrottleReason;
import dev.luciora.bridge.LatencyDriver;
import dev.luciora.bridge.LatencyDriver.Marker;
import dev.luciora.client.config.ReflexConfig;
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
        record ModeCall(long chain, boolean enabled, boolean boost, int intervalUs) {}

        final List<ModeCall> modeCalls = new ArrayList<>();
        final List<Marker> markers = new ArrayList<>();
        int modeStatus = OK;
        int sleepStatus = OK;

        @Override
        public int mode(long chain, boolean enabled, boolean boost, int intervalUs) {
            modeCalls.add(new ModeCall(chain, enabled, boost, intervalUs));
            return modeStatus;
        }

        @Override
        public int sleep(long chain, long timeoutNs) {
            return sleepStatus;
        }

        @Override
        public int mark(long chain, long frame, Marker marker) {
            markers.add(marker);
            return OK;
        }

        @Override
        public int collect(long chain, long generation, LatencyCollector collector) {
            return OK;
        }
    }

    @Test
    void reportsRuntimeAndDriverSupportWithoutChangingPreferences() {
        ReflexConfig config = new ReflexConfig();
        config.setMode(ReflexMode.ON_BOOST);
        var controller = new ReflexController(config);
        var driver = new FakeDriver();
        assertEquals(ReflexController.Status.NOT_READY, controller.status());
        assertFalse(controller.canChangeMode());
        controller.onRuntimeUnavailable(LatencyDriver.INVALID_ARGUMENT);
        assertEquals(ReflexController.Status.RUNTIME_UNAVAILABLE, controller.status());
        assertEquals(LatencyDriver.INVALID_ARGUMENT, controller.failureStatus());
        controller.onDeviceReady(driver, 1);
        assertEquals(ReflexController.Status.UNSUPPORTED, controller.status());
        assertFalse(controller.canAttach());
        controller.onDeviceUnsupported(3);
        assertFalse(controller.isSupported());
        assertEquals(ReflexMode.OFF, controller.displayedMode());
        assertEquals(ReflexMode.ON_BOOST, config.mode());

        controller.onDeviceReady(driver, 2);
        assertEquals(ReflexController.Status.NO_SWAPCHAIN, controller.status());
        assertTrue(controller.canChangeMode());
        assertFalse(controller.canStartBenchmark(true));
        assertEquals(ReflexMode.ON_BOOST, controller.displayedMode());
        controller.attach(31L);
        assertEquals(ReflexController.Status.READY, controller.status());
        assertFalse(controller.canStartBenchmark(false));
        assertTrue(controller.canStartBenchmark(true));
        controller.benchmarks().start(controller.frames(), 120, false, 800, 600, controller.revision());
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
        var config = new ReflexConfig();
        config.setMode(ReflexMode.ON);
        var controller = new ReflexController(config);
        var driver = new FakeDriver();
        controller.onDeviceReady(driver, 3);
        controller.attach(1L);
        driver.modeStatus = LatencyDriver.ERROR;
        controller.begin(FramerateThrottleReason.NONE, false, true, 120, true, null);
        assertEquals(ReflexController.Status.DRIVER_ERROR, controller.status());
        assertEquals(LatencyDriver.ERROR, controller.failureStatus());
        assertFalse(controller.canChangeMode());
        assertFalse(controller.canStartBenchmark(true));
        controller.detach(1L);
        controller.attach(2L);
        assertEquals(ReflexController.Status.READY, controller.status());
        assertEquals(LatencyDriver.OK, controller.failureStatus());
        driver.modeStatus = LatencyDriver.DEVICE_LOST;
        controller.begin(FramerateThrottleReason.NONE, false, true, 120, true, null);
        assertEquals(ReflexController.Status.DEVICE_LOST, controller.status());
        assertFalse(controller.isSupported());
        assertEquals(ReflexMode.OFF, controller.displayedMode());
        assertEquals(ReflexMode.ON, config.mode());
        controller.detach(2L);
        assertFalse(controller.canAttach());
        assertEquals(ReflexController.Status.DEVICE_LOST, controller.status());
    }

    @Test
    void throttleAndBenchmarkPriorityResolveExpectedMode() {
        ReflexConfig config = new ReflexConfig();
        FakeDriver driver = new FakeDriver();
        ReflexController controller = new ReflexController(config);
        controller.onDeviceReady(driver, 3);
        controller.attach(100L);

        // Unthrottled ON_BOOST stays ON_BOOST.
        config.setMode(ReflexMode.ON_BOOST);
        controller.begin(FramerateThrottleReason.NONE, false, true, 120, true, null);
        assertEquals(ReflexMode.ON_BOOST, controller.frames().applied());
        controller.frames().cancel();

        // Losing focus need not trigger the vanilla AFK limiter.
        controller.begin(FramerateThrottleReason.NONE, false, false, 120, true, null);
        assertEquals(ReflexMode.ON, controller.frames().applied());
        assertEquals(ReflexMode.ON_BOOST, config.mode());
        controller.frames().cancel();

        // Any throttle reason downgrades ON_BOOST to ON.
        controller.begin(FramerateThrottleReason.OUT_OF_LEVEL_MENU, false, true, 60, true, null);
        assertEquals(ReflexMode.ON, controller.frames().applied());
        controller.frames().cancel();

        // Active benchmark overrides config mode and throttle downgrade.
        config.setMode(ReflexMode.OFF);
        controller.begin(FramerateThrottleReason.OUT_OF_LEVEL_MENU, false, true, 120, true, ReflexMode.ON_BOOST);
        assertEquals(ReflexMode.ON_BOOST, controller.frames().applied());
        controller.frames().cancel();

        // Heavy throttling always forces OFF, even over an active benchmark.
        controller.begin(FramerateThrottleReason.WINDOW_ICONIFIED, true, false, 10, true, ReflexMode.ON_BOOST);
        assertEquals(ReflexMode.OFF, controller.frames().applied());
    }

    @Test
    void pollHookOrderingMatchesNormalAndEarlyReturnPaths() {
        ReflexConfig config = new ReflexConfig();
        ReflexController controller = new ReflexController(config);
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
        controller.onDeviceReady(new FakeDriver(), 2);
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
            c.begin(FramerateThrottleReason.NONE, false, true, 60, true, null);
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
    void deviceAndSwapchainLifecycleDrainsAndClearsState() {
        ReflexConfig config = new ReflexConfig();
        config.setMode(ReflexMode.ON);
        FakeDriver driver = new FakeDriver();
        ReflexController controller = new ReflexController(config);

        assertFalse(controller.canAttach());
        assertThrows(IllegalStateException.class, () -> controller.attach(55L));

        controller.onDeviceReady(driver, 3);
        assertEquals(3, controller.revision());
        assertNotNull(controller.frames());
        assertTrue(controller.canAttach());

        controller.attach(55L);
        assertFalse(controller.canAttach());
        assertTrue(controller.frames().attached());
        assertEquals(55L, controller.frames().chain());

        controller.begin(FramerateThrottleReason.NONE, false, true, 60, true, null);
        // Mismatched or zero handles must not detach the active swapchain.
        controller.detach(0L);
        controller.detach(99L);
        assertTrue(controller.frames().attached());

        controller.onDeviceClosing();
        assertNull(controller.frames());
        assertEquals(0, controller.revision());
        assertFalse(controller.canAttach());
        assertEquals(2, driver.modeCalls.size());
        assertEquals(new FakeDriver.ModeCall(55L, false, false, 0), driver.modeCalls.getLast());
    }

    @Test
    void onDeviceClosingClearsStateEvenWhenDetachFails() {
        ReflexConfig config = new ReflexConfig();
        config.setMode(ReflexMode.ON);
        FakeDriver driver = new FakeDriver();
        ReflexController controller = new ReflexController(config);
        controller.onDeviceReady(driver, 3);
        controller.attach(55L);
        controller.begin(FramerateThrottleReason.NONE, false, true, 60, true, null);

        driver.modeStatus = LatencyDriver.ERROR;
        assertThrows(IllegalStateException.class, controller::onDeviceClosing);
        assertNull(controller.frames());
        assertEquals(0, controller.revision());
        assertFalse(controller.canAttach());
    }

    @Test
    void clickHonorsFlashSettingAndMarksSimulatingFrame() {
        ReflexConfig config = new ReflexConfig();
        FakeDriver driver = new FakeDriver();
        ReflexController controller = new ReflexController(config);
        controller.onDeviceReady(driver, 2);
        controller.attach(12L);
        controller.begin(FramerateThrottleReason.NONE, false, true, 60, true, null);

        controller.click();
        assertFalse(controller.flashing());
        assertTrue(driver.markers.contains(Marker.TRIGGER_FLASH));

        config.setFlash(true);
        controller.click();
        assertTrue(controller.flashing());
    }
}
