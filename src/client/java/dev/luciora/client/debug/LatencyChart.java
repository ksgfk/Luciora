package dev.luciora.client.debug;

import dev.luciora.diagnostics.LatencyCollector;
import dev.luciora.diagnostics.LatencySample.Metric;
import net.minecraft.client.gui.Font;
import net.minecraft.client.gui.GuiGraphicsExtractor;

/** One column per frame. Scale to the recent P95; gaps represent unreported values. */
final class LatencyChart {
    private static final Metric[] SERIES = {Metric.INPUT_TO_GPU, Metric.QUEUE, Metric.GPU, Metric.SLEEP};
    private static final int[] COLORS = {0xff78efb2, 0xffffd274, 0xff76beff, 0xffcf95ff};

    private LatencyChart() {}

    static int scale(LatencyCollector.Snapshot snapshot) {
        int maxMs = 5;
        for (Metric metric : SERIES) {
            double p95 = snapshot.get(metric).p95();
            while (maxMs < 40 && p95 > maxMs * 0.9) maxMs *= 2;
        }
        return maxMs;
    }

    static void draw(GuiGraphicsExtractor g, Font font, LatencyCollector samples, int x, int bottom, int width, int maxMs) {
        g.fill(x - 3, bottom - 44, x + width + 3, bottom + 2, 0xe0101722);
        g.text(font, maxMs + "ms", x, bottom - 43, 0xffadc0d5, false);
        g.text(font, "0", x, bottom - 8, 0xffadc0d5, false);
        x += 26;
        width -= 26;
        int usPerPixel = maxMs * 1000 / 40;
        for (int h = 0; h <= 40; h += 10) g.fill(x, bottom - h, x + width, bottom - h + 1, 0xff303b48);
        for (int series = 0; series < SERIES.length; series++) {
            int previous = -1;
            int low = -1;
            int high = -1;
            int start = 0;
            for (int col = 0; col <= width; col++) {
                var frame = col == width ? null : samples.get(samples.newest() - width + 1 + col);
                long us = frame == null ? -1 : frame.micros(SERIES[series]);
                int height = us < 0 ? -1 : (int) Math.min(40, (us + usPerPixel / 2) / usPerPixel);
                int from = previous < 0 || height < 0 ? height : previous;
                previous = height;
                // Coalesce adjacent columns with the same vertical extent. The sentinel ends the last run.
                if (low == Math.min(from, height) && high == Math.max(from, height)) continue;
                if (low >= 0) g.fill(x + start, bottom - high, x + col, bottom - low + 1, COLORS[series]);
                start = col;
                low = Math.min(from, height);
                high = Math.max(from, height);
            }
        }
    }
}
