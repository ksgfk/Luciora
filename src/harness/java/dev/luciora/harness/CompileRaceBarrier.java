package dev.luciora.harness;

import com.mojang.blaze3d.systems.RenderSystem;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher.RenderSection;

/**
 * Deterministic harness-only worker barrier used by TerrainRegressionProbe (P1-03)
 * to pause an async CompileTask right before empty publication or buffer upload.
 */
public final class CompileRaceBarrier {
    public enum Point {
        BEFORE_EMPTY_PUBLISH,
        BEFORE_UPLOAD
    }

    private static final long TIMEOUT_MS = 10_000L;
    private static volatile Active active;

    private static final class Active {
        final Point point;
        final RenderSection slot;
        final AtomicBoolean claimed = new AtomicBoolean(false);
        final CountDownLatch arrived = new CountDownLatch(1);
        final CountDownLatch release = new CountDownLatch(1);
        final CountDownLatch completed = new CountDownLatch(1);
        volatile boolean timedOut;

        Active(Point point, RenderSection slot) {
            this.point = point;
            this.slot = slot;
        }
    }

    private CompileRaceBarrier() {
    }

    public static void arm(Point point, RenderSection slot) {
        clear();
        active = new Active(point, slot);
    }

    public static boolean arrived() {
        Active current = active;
        return current != null && current.arrived.getCount() == 0;
    }

    public static void releaseAndAwait() {
        Active current = active;
        if (current == null) {
            return;
        }
        current.release.countDown();
        try {
            if (!current.completed.await(TIMEOUT_MS, TimeUnit.MILLISECONDS)) {
                throw new IllegalStateException("P1-03 race barrier worker did not complete after release (" + current.point + ")");
            }
            if (current.timedOut) {
                throw new IllegalStateException("P1-03 race barrier timed out waiting for release (" + current.point + ")");
            }
        } catch (InterruptedException interrupted) {
            Thread.currentThread().interrupt();
            throw new IllegalStateException("Interrupted waiting for P1-03 race barrier", interrupted);
        } finally {
            if (active == current) {
                active = null;
            }
        }
    }

    public static void clear() {
        Active current = active;
        active = null;
        if (current != null) {
            current.release.countDown();
        }
    }

    public static void awaitIfArmed(Point point, RenderSection slot) {
        if (RenderSystem.isOnRenderThread()) {
            return;
        }
        Active current = active;
        if (current == null || current.point != point || current.slot != slot) {
            return;
        }
        if (!current.claimed.compareAndSet(false, true)) {
            return;
        }
        current.arrived.countDown();
        try {
            if (!current.release.await(TIMEOUT_MS, TimeUnit.MILLISECONDS)) {
                current.timedOut = true;
            }
        } catch (InterruptedException interrupted) {
            Thread.currentThread().interrupt();
            current.timedOut = true;
        }
    }

    public static void markCompleted(RenderSection slot) {
        if (RenderSystem.isOnRenderThread()) {
            return;
        }
        Active current = active;
        if (current != null && current.slot == slot && current.claimed.get()) {
            current.completed.countDown();
        }
    }
}
