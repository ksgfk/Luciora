package dev.luciora.bridge;

import java.lang.foreign.Arena;
import java.lang.foreign.MemoryLayout;
import java.lang.foreign.MemorySegment;

import static java.lang.foreign.MemoryLayout.sequenceLayout;
import static java.lang.foreign.MemoryLayout.structLayout;
import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

public final class AtlasLayouts {
    private AtlasLayouts() {}

    static final MemoryLayout ATLAS_SPRITE = structLayout(ADDRESS, sequenceLayout(10, JAVA_INT));

    public static MemorySegment allocate(Arena arena, int count) {
        return arena.allocate(ATLAS_SPRITE, count);
    }

    public static void writeSprite(MemorySegment data, int index, long pixels, int pixelCount, int stride, int current, int next,
                                   int x, int y, int width, int height, int padding, int progress) {
        long at = index * ATLAS_SPRITE.byteSize();
        data.set(JAVA_LONG, at, pixels);
        data.set(JAVA_INT, at + 8, pixelCount);
        data.set(JAVA_INT, at + 12, stride);
        data.set(JAVA_INT, at + 16, current);
        data.set(JAVA_INT, at + 20, next);
        data.set(JAVA_INT, at + 24, x);
        data.set(JAVA_INT, at + 28, y);
        data.set(JAVA_INT, at + 32, width);
        data.set(JAVA_INT, at + 36, height);
        data.set(JAVA_INT, at + 40, padding);
        data.set(JAVA_INT, at + 44, progress);
    }
}
