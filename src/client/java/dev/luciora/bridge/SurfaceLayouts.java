package dev.luciora.bridge;

import java.lang.foreign.MemoryLayout;
import java.lang.foreign.MemorySegment;

import static java.lang.foreign.MemoryLayout.sequenceLayout;
import static java.lang.foreign.MemoryLayout.structLayout;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

public final class SurfaceLayouts {
    private SurfaceLayouts() {}

    static final MemoryLayout PACING_DESC = structLayout(JAVA_LONG, JAVA_INT, JAVA_INT, JAVA_INT, JAVA_INT);
    static final MemoryLayout SAMPLE = sequenceLayout(14, JAVA_LONG);

    static void writePacing(MemorySegment target, LatencyDriver.Pacing pacing) {
        target.set(JAVA_LONG, 0, pacing.waitTimeoutMs());
        target.set(JAVA_INT, 8, pacing.reflexMode().id);
        target.set(JAVA_INT, 12, pacing.minimumIntervalUs());
        target.set(JAVA_INT, 16, pacing.vsync() ? 1 : 0);
        target.set(JAVA_INT, 20, 0);
    }

    static void readTimings(MemorySegment reports, int count, long generation, LatencyDriver.TimingSink sink) {
        for (int i = 0; i < count; ++i) {
            long base = i * SAMPLE.byteSize();
            sink.accept(generation, new LatencyDriver.Timing(
                    reports.get(JAVA_LONG, base), reports.get(JAVA_LONG, base + 8),
                    reports.get(JAVA_LONG, base + 16), reports.get(JAVA_LONG, base + 24),
                    reports.get(JAVA_LONG, base + 32), reports.get(JAVA_LONG, base + 40),
                    reports.get(JAVA_LONG, base + 48), reports.get(JAVA_LONG, base + 56),
                    reports.get(JAVA_LONG, base + 64), reports.get(JAVA_LONG, base + 72),
                    reports.get(JAVA_LONG, base + 80), reports.get(JAVA_LONG, base + 88),
                    reports.get(JAVA_LONG, base + 96), reports.get(JAVA_LONG, base + 104)));
        }
    }
}
