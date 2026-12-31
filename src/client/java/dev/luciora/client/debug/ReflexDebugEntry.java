package dev.luciora.client.debug;

import dev.luciora.client.reflex.ReflexClient;
import dev.luciora.client.reflex.ReflexFrameController;
import dev.luciora.client.reflex.ReflexMode;
import dev.luciora.diagnostics.LatencySample.Metric;
import dev.luciora.diagnostics.LatencyStatistics;
import java.util.Locale;
import net.minecraft.client.Minecraft;
import net.minecraft.client.gui.GuiGraphicsExtractor;

public final class ReflexDebugEntry {
    private static final Metric[] METRICS = {Metric.INPUT_TO_GPU, Metric.FRAME_TO_GPU, Metric.QUEUE, Metric.GPU,
        Metric.SIMULATION, Metric.SUBMIT, Metric.DRIVER, Metric.PRESENT, Metric.SLEEP};
    private static final String[] LABELS = {"Input > GPU end", "Frame > GPU end", "OS queue", "GPU", "Simulation",
        "Render submit", "Driver", "Present call", "Sleep"};
    private static final int[] COLORS = {0xff78efb2, 0xffdbe6f0, 0xffffd274, 0xff76beff, 0xffdbe6f0,
        0xffdbe6f0, 0xffdbe6f0, 0xffdbe6f0, 0xffcf95ff};
    private static final int WIDTH = 188;
    private final String[] medians = new String[METRICS.length];
    private final String[] tails = new String[METRICS.length];
    private String header;
    private String status;
    private String coverage;
    private String footer;
    private long nextUpdate;
    private int rows;
    private int chartMaxMs = 40;

    public void draw(Minecraft mc, GuiGraphicsExtractor g) {
        boolean debug = mc.debugEntries.isOverlayVisible() && mc.getDebugOverlay().showDebugScreen();
        var config = ReflexClient.CONFIG;
        if (!debug && !config.chart && !config.flash) return;
        g.nextStratum();
        if (config.flash) {
            int mid = g.guiHeight() / 2;
            g.fill(0, mid - 10, 20, mid + 10, ReflexClient.flashing() ? 0xffffffff : 0xff202020);
        }
        if (!debug && !config.chart) return;
        var frames = ReflexClient.frames();
        long now = System.nanoTime();
        if (header == null || now >= nextUpdate) {
            nextUpdate = now + 250_000_000L;
            update(frames, now);
        }
        int x = g.guiWidth() - WIDTH - 5;
        int y = g.guiHeight() - 6;
        if (config.chart && frames != null && frames.active()) {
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
            g.text(mc.font, LABELS[i], x, line, COLORS[i], false);
            g.text(mc.font, medians[i], x + 139 - mc.font.width(medians[i]), line, COLORS[i], false);
            g.text(mc.font, tails[i], x + WIDTH - mc.font.width(tails[i]), line, COLORS[i], false);
        }
        g.text(mc.font, footer, x, y - 9, 0xfff7db98, false);
    }

    private void update(ReflexFrameController frames, long now) {
        rows = 0;
        header = "Luciora | Reflex unavailable";
        status = "Pacing: Minecraft";
        footer = "Ctrl+F10: mode / Ctrl+F9: A/B";
        if (frames == null || !frames.active() || frames.applied() == null) {
            if (frames != null && frames.failureStatus() != 0) status += " | status " + frames.failureStatus();
            return;
        }
        ReflexMode mode = frames.applied();
        var snapshot = frames.samples().snapshot(now - 5_000_000_000L, frames.generation(), mode.ordinal(), frames.interval());
        chartMaxMs = LatencyChart.scale(snapshot);
        header = "Reflex " + mode + " | NV rev " + ReflexClient.revision() + " | " + frames.timeouts() + " T/O";
        double frameMs = snapshot.get(Metric.FRAME_INTERVAL).mean();
        status = (frames.lastPaced() ? "Driver" : "Minecraft") + " | " + (frameMs > 0 ? Math.round(1000 / frameMs) + " FPS" : "N/A")
                + (frames.interval() == 0 ? "" : " | cap " + Math.round(1_000_000.0 / frames.interval()));
        coverage = "ms    " + snapshot.get(Metric.INPUT_TO_GPU).count() + "/" + snapshot.frames();
        rows = METRICS.length;
        for (int i = 0; i < rows; i++) {
            LatencyStatistics stat = snapshot.get(METRICS[i]);
            medians[i] = format(stat.p50());
            tails[i] = format(stat.p95());
        }
        var result = ReflexClient.result();
        if (ReflexClient.benchmark() != null) footer = ReflexClient.benchmark().progress(now);
        else if (result != null && result.offMs() > 0) {
            double on = mode == ReflexMode.ON_BOOST ? result.boostMs() : result.onMs();
            if (Double.isFinite(on)) footer = String.format(Locale.ROOT, "A/B %s saved %+.2f ms (%+.1f%%)",
                    mode == ReflexMode.ON_BOOST ? "Boost" : "On", result.offMs() - on, 100 * (1 - on / result.offMs()));
        }
    }

    private static String format(double value) {
        return Double.isFinite(value) ? String.format(Locale.ROOT, "%.2f", value) : "N/A";
    }
}
