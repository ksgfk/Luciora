package dev.luciora.bridge;

import java.lang.foreign.MemoryLayout;
import java.lang.foreign.MemorySegment;

import static java.lang.foreign.MemoryLayout.sequenceLayout;
import static java.lang.foreign.MemoryLayout.structLayout;
import static java.lang.foreign.ValueLayout.JAVA_FLOAT;
import static java.lang.foreign.ValueLayout.JAVA_INT;

public final class FrameLayouts {
    private FrameLayouts() {}

    public record PresentResult(boolean presented, boolean reflexFallback) {}
    static final MemoryLayout PRESENT_DESC = structLayout(JAVA_INT, JAVA_INT, sequenceLayout(4, JAVA_FLOAT), JAVA_INT, JAVA_INT);
    static final MemoryLayout PRESENT_RESULT = structLayout(JAVA_INT, JAVA_INT);

    static void writePresent(MemorySegment frame, int width, int height, float r, float g, float b, float a, boolean forceRecreate) {
        frame.set(JAVA_INT, 0, width);
        frame.set(JAVA_INT, 4, height);
        frame.set(JAVA_FLOAT, 8, r);
        frame.set(JAVA_FLOAT, 12, g);
        frame.set(JAVA_FLOAT, 16, b);
        frame.set(JAVA_FLOAT, 20, a);
        frame.set(JAVA_INT, 24, forceRecreate ? 1 : 0);
        frame.set(JAVA_INT, 28, 0);
    }

    static PresentResult decode(MemorySegment result) {
        return new PresentResult(result.get(JAVA_INT, 0) != 0, result.get(JAVA_INT, 4) != 0);
    }
}
