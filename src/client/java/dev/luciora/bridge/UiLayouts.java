package dev.luciora.bridge;

import java.lang.foreign.Arena;
import java.lang.foreign.MemoryLayout;
import java.lang.foreign.MemorySegment;

import static java.lang.foreign.MemoryLayout.sequenceLayout;
import static java.lang.foreign.MemoryLayout.structLayout;
import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_FLOAT;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

public final class UiLayouts {
    private UiLayouts() {}

    public enum Blend {
        TRANSLUCENT(0), MOJANG_LOGO(1), ADDITIVE(2), OPAQUE(3), INVERT(4);

        private final int id;
        Blend(int id) { this.id = id; }
    }

    public static final int REPEAT = 1;
    public static final int LINEAR = 2;
    public static final int GRAYSCALE = 4;

    public record UiFrame(long panorama, float spin, int blurRadius, int blurSplit, MemorySegment vertices, int vertexCount,
                          MemorySegment batches, int batchCount) {
        public UiFrame {
            if (vertexCount < 0 || batchCount < 0 || !vertices.isNative() || !batches.isNative()
                    || vertexCount * UI_VERTEX.byteSize() > vertices.byteSize() || batchCount * UI_BATCH.byteSize() > batches.byteSize()) {
                throw new IllegalArgumentException("Invalid UI streams");
            }
        }
    }

    static final MemoryLayout UI_VERTEX = structLayout(sequenceLayout(4, JAVA_FLOAT), JAVA_INT, JAVA_INT);
    static final MemoryLayout UI_BATCH = structLayout(ADDRESS, sequenceLayout(8, JAVA_INT));
    static final MemoryLayout UI_FRAME_DESC = structLayout(ADDRESS, JAVA_FLOAT, JAVA_INT, JAVA_INT, JAVA_INT, ADDRESS, ADDRESS, JAVA_INT, JAVA_INT);

    public static MemorySegment vertices(Arena arena, int count) { return arena.allocate(UI_VERTEX, count); }
    public static MemorySegment batches(Arena arena, int count) { return arena.allocate(UI_BATCH, count); }

    public static void writeVertex(MemorySegment vertices, int index, float x, float y) {
        long at = index * UI_VERTEX.byteSize();
        vertices.set(JAVA_FLOAT, at, x);
        vertices.set(JAVA_FLOAT, at + 4, y);
        vertices.set(JAVA_FLOAT, at + 8, 0);
        vertices.set(JAVA_FLOAT, at + 12, 0);
        vertices.set(JAVA_INT, at + 16, -1);
        vertices.set(JAVA_INT, at + 20, 0);
    }

    public static void writeColor(MemorySegment vertices, int index, int color) {
        vertices.set(JAVA_INT, index * UI_VERTEX.byteSize() + 16, color);
    }

    public static void writeUv(MemorySegment vertices, int index, float u, float v) {
        long at = index * UI_VERTEX.byteSize();
        vertices.set(JAVA_FLOAT, at + 8, u);
        vertices.set(JAVA_FLOAT, at + 12, v);
    }

    public static void writeBatch(MemorySegment batches, int index, long texture, int x, int y, int width, int height,
                                  int firstQuad, int quadCount, Blend mode, int flags) {
        long at = index * UI_BATCH.byteSize();
        batches.set(JAVA_LONG, at, texture);
        batches.set(JAVA_INT, at + 8, x);
        batches.set(JAVA_INT, at + 12, y);
        batches.set(JAVA_INT, at + 16, width);
        batches.set(JAVA_INT, at + 20, height);
        batches.set(JAVA_INT, at + 24, firstQuad);
        batches.set(JAVA_INT, at + 28, quadCount);
        batches.set(JAVA_INT, at + 32, mode.id);
        batches.set(JAVA_INT, at + 36, flags);
    }

    public static void writeQuadCount(MemorySegment batches, int index, int count) {
        batches.set(JAVA_INT, index * UI_BATCH.byteSize() + 28, count);
    }

    static void writeFrame(MemorySegment frame, UiFrame ui) {
        // The downcall sees the descriptor only, so the JVM cannot check its nested pointers.
        checkStream(ui.vertices());
        checkStream(ui.batches());
        frame.set(JAVA_LONG, 0, ui.panorama());
        frame.set(JAVA_FLOAT, 8, ui.spin());
        frame.set(JAVA_INT, 12, ui.blurRadius());
        frame.set(JAVA_INT, 16, ui.blurSplit());
        frame.set(JAVA_INT, 20, ui.vertexCount());
        frame.set(ADDRESS, 24, ui.vertices());
        frame.set(ADDRESS, 32, ui.batches());
        frame.set(JAVA_INT, 40, ui.batchCount());
        frame.set(JAVA_INT, 44, 0);
    }

    private static void checkStream(MemorySegment stream) {
        if (!stream.scope().isAlive()) throw new IllegalStateException("UI stream closed");
        if (!stream.isAccessibleBy(Thread.currentThread())) throw new WrongThreadException("UI stream belongs to another thread");
    }
}
