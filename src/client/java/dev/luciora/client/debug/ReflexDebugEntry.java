package dev.luciora.client.debug;

import dev.luciora.client.config.LucioraConfig.ReflexOverlayMode;
import dev.luciora.client.gui.ReflexText;
import dev.luciora.client.reflex.ReflexController;
import dev.luciora.client.reflex.ReflexFrameController;
import dev.luciora.client.reflex.ReflexMode;
import dev.luciora.diagnostics.LatencySample.Metric;
import dev.luciora.diagnostics.LatencyStatistics;
import java.util.Locale;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.GuiGraphicsExtractor;
import net.minecraft.network.chat.Component;

import static dev.luciora.client.gui.ReflexText.hud;

public final class ReflexDebugEntry {
    private static final Metric[] METRICS = {Metric.INPUT_TO_GPU, Metric.FRAME_TO_GPU, Metric.QUEUE, Metric.GPU,
        Metric.SIMULATION, Metric.SUBMIT, Metric.DRIVER, Metric.PRESENT, Metric.SLEEP};
    private static final int[] COLORS = {0xff78efb2, 0xffdbe6f0, 0xffffd274, 0xff76beff, 0xffdbe6f0,
        0xffdbe6f0, 0xffdbe6f0, 0xffdbe6f0, 0xffcf95ff};
    private static final int WIDTH = 188;
    private final Component[] labels = new Component[METRICS.length];
    private final String[] medians = new String[METRICS.length];
    private final String[] tails = new String[METRICS.length];
    private Component header;
    private Component status;
    private Component coverage;
    private Component footer;
    private long nextUpdate;
    private int rows;
    private int chartMaxMs = 40;

    public ReflexDebugEntry() {
        for (int i = 0; i < METRICS.length; i++) labels[i] = hud("metric." + METRICS[i].name().toLowerCase(Locale.ROOT));
    }

    public void draw(Minecraft mc, GuiGraphicsExtractor g, ReflexController reflex) {
        if (mc.gui.screen() != null || mc.gui.overlay() != null) return;
        boolean debug = mc.debugEntries.isOverlayVisible() && mc.getDebugOverlay().showDebugScreen();
        var config = reflex.config();
        boolean panel = debug || config.overlay() != ReflexOverlayMode.OFF;
        if (!panel && !config.flash()) return;
        g.nextStratum();
        if (config.flash()) {
            int mid = g.guiHeight() / 2;
            g.fill(0, mid - 10, 20, mid + 10, reflex.flashing() ? 0xffffffff : 0xff202020);
        }
        if (!panel) return;
        var frames = reflex.frames();
        long now = System.nanoTime();
        if (header == null || now >= nextUpdate) {
            nextUpdate = now + 250_000_000L;
            update(reflex, frames, now);
        }
        int x = g.guiWidth() - WIDTH - 5;
        int y = g.guiHeight() - 6;
        if (config.overlay() == ReflexOverlayMode.CHART && frames != null && frames.active() && frames.applied() != null) {
            LatencyChart.draw(g, mc.font, frames.samples(), x, y, WIDTH, chartMaxMs);
            y -= 49;
        }
        int top = Math.max(2, y - 45 - rows * 10);
        g.fill(x - 3, top - 2, x + WIDTH + 3, y + 2, 0xe0101722);
        g.text(mc.font, header, x, top, 0xff8eeccd, false);
        g.text(mc.font, status, x, top + 11, 0xffadc0d5, false);
        if (rows > 0) {
            g.text(mc.font, coverage, x, top + 22, 0xffadc0d5, false);
            g.text(mc.font, "P50", x + 121, top + 22, 0xffadc0d5, false);
            g.text(mc.font, "P95", x + 170, top + 22, 0xffadc0d5, false);
        }
        for (int i = 0; i < rows; i++) {
            int line = top + 34 + i * 10;
            g.text(mc.font, labels[i], x, line, COLORS[i], false);
            g.text(mc.font, medians[i], x + 139 - mc.font.width(medians[i]), line, COLORS[i], false);
            g.text(mc.font, tails[i], x + WIDTH - mc.font.width(tails[i]), line, COLORS[i], false);
        }
        g.text(mc.font, footer, x, y - 9, 0xfff7db98, false);
    }

    private void update(ReflexController reflex, ReflexFrameController frames, long now) {
        rows = 0;
        footer = hud("settings");
        if (frames == null || !frames.active() || frames.applied() == null) {
            header = hud("unavailable");
            status = reflex.failureStatus() == 0 ? hud("vanilla") : hud("error", reflex.failureStatus());
            return;
        }
        ReflexMode mode = frames.applied();
        var snapshot = frames.samples().snapshot(now - 5_000_000_000L, frames.generation(), mode.ordinal(), frames.interval());
        chartMaxMs = LatencyChart.scale(snapshot);
        header = hud("header", ReflexText.mode(mode), frames.timeouts());
        double frameMs = snapshot.get(Metric.FRAME_INTERVAL).mean();
        var pacing = hud("pacing", frames.lastPaced() ? hud("metric.driver") : Component.literal("Minecraft"),
                frameMs > 0 ? Math.round(1000 / frameMs) : "—");
        if (frames.interval() > 0) pacing.append(hud("cap", Math.round(1_000_000.0 / frames.interval())));
        status = pacing;
        coverage = hud("coverage", snapshot.get(Metric.INPUT_TO_GPU).count(), snapshot.frames());
        rows = METRICS.length;
        for (int i = 0; i < rows; i++) {
            LatencyStatistics stat = snapshot.get(METRICS[i]);
            medians[i] = format(stat.p50());
            tails[i] = format(stat.p95());
        }
        var benchmarks = reflex.benchmarks();
        var result = benchmarks.result();
        if (benchmarks.active()) footer = ReflexText.progress(benchmarks.benchmark().progress(now));
        else if (result != null && result.offMs() > 0) {
            ReflexMode compared = mode == ReflexMode.ON_BOOST ? ReflexMode.ON_BOOST : ReflexMode.ON;
            double on = compared == ReflexMode.ON_BOOST ? result.boostMs() : result.onMs();
            if (Double.isFinite(on)) footer = hud("saved", ReflexText.mode(compared),
                    String.format(Locale.ROOT, "%+.2f", result.offMs() - on), String.format(Locale.ROOT, "%+.1f%%", 100 * (1 - on / result.offMs())));
        }
    }

    private static String format(double value) {
        return Double.isFinite(value) ? String.format(Locale.ROOT, "%.2f", value) : "—";
    }
}
