package dev.luciora.client.debug;

import dev.luciora.diagnostics.LatencyCollector;
import dev.luciora.diagnostics.LatencySample.Metric;
import net.minecraft.client.gui.GuiGraphicsExtractor;

/** One column per frame, 1 px/ms. Gaps represent unreported values. */
final class LatencyChart {
    private static final Metric[] SERIES = {Metric.INPUT_TO_GPU, Metric.QUEUE, Metric.GPU, Metric.SLEEP};
    private static final int[] COLORS = {0xff78efb2, 0xffffd274, 0xff76beff, 0xffcf95ff};

    private LatencyChart() {}

    static void draw(GuiGraphicsExtractor g, LatencyCollector samples, int x, int bottom, int width) {
        g.fill(x - 3, bottom - 44, x + width + 3, bottom + 2, 0xe0101722);
        for (int ms = 10; ms <= 40; ms += 10) g.fill(x, bottom - ms, x + width, bottom - ms + 1, 0xff303b48);
        for (int series = 0; series < SERIES.length; series++) {
            int previous = -1;
            for (int col = 0; col < width; col++) {
                var frame = samples.get(samples.newest() - width + 1 + col);
                long us = frame == null ? -1 : frame.micros(SERIES[series]);
                if (us < 0) {
                    previous = -1;
                    continue;
                }
                int height = (int) Math.min(40, (us + 500) / 1000);
                if (previous < 0) previous = height;
                g.fill(x + col, bottom - Math.max(previous, height), x + col + 1, bottom - Math.min(previous, height) + 1, COLORS[series]);
                previous = height;
            }
        }
    }
}
