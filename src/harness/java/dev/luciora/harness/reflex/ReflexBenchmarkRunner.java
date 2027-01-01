package dev.luciora.harness.reflex;

import dev.luciora.client.reflex.ReflexController;
import dev.luciora.harness.LucioraHarness;
import java.util.Objects;
import net.minecraft.client.Minecraft;
import org.slf4j.Logger;
import org.slf4j.LoggerFactory;

public final class ReflexBenchmarkRunner implements LucioraHarness.Task {
    private static final Logger LOGGER = LoggerFactory.getLogger("LucioraHarness");
    private static final long LOAD_TIMEOUT_NS = 90_000_000_000L;
    private static final long SETTLE_DELAY_NS = 5_000_000_000L;

    private final ReflexController reflex;
    private final LucioraHarness.ResultSink sink;
    private long started;
    private long loaded;
    private boolean autoStarted;
    private boolean done;

    public ReflexBenchmarkRunner(ReflexController reflex, LucioraHarness.ResultSink sink) {
        this.reflex = Objects.requireNonNull(reflex, "reflex");
        this.sink = sink;
    }

    @Override
    public void beforePoll(Minecraft mc) {
        if (done || autoStarted) return;
        long now = System.nanoTime();
        if (started == 0) started = now;
        if (now - started > LOAD_TIMEOUT_NS) {
            finish(mc, false, "timeout waiting for world load");
            return;
        }
        if (mc.level == null || !mc.isGameLoadFinished() || mc.gui.overlay() != null || mc.gui.screen() != null) return;
        if (loaded == 0) loaded = now;
        if (now - loaded < SETTLE_DELAY_NS) return;
        autoStarted = true;
        if (reflex.startBenchmark(mc)) LOGGER.info("Reflex benchmark started (318 s)");
        else finish(mc, false, "Cannot start benchmark: " + reflex.status());
    }

    @Override
    public void afterPoll(Minecraft mc) {
        if (done || !autoStarted) return;
        var benchmarks = reflex.benchmarks();
        if (benchmarks.active() && mc.gui.screen() != null) benchmarks.cancel("screen opened during automated benchmark");
        if (benchmarks.busy()) return;
        var result = benchmarks.result();
        if (result != null) {
            boolean valid = Double.isFinite(result.offMs()) && Double.isFinite(result.onMs()) && Double.isFinite(result.boostMs());
            finish(mc, valid, result.summary() + "; " + result.directory());
        } else {
            String reason = benchmarks.lastError();
            finish(mc, false, reason != null ? reason : "benchmark cancelled or export failed");
        }
    }

    @Override
    public void onStopping(Minecraft mc) {
        if (!done) {
            done = true;
            sink.fail(mc, "stopped before completion");
        }
    }

    private void finish(Minecraft mc, boolean passed, String detail) {
        if (done) return;
        done = true;
        if (passed) sink.pass(mc, detail);
        else sink.fail(mc, detail);
        mc.stop();
    }
}
