package dev.luciora.bridge;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_FLOAT;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;

/** One reusable, synchronous ABI packet. All offsets are bytes in luciora/bridge.h. */
public final class SceneFrameWriter implements AutoCloseable {
    static final int FRAME_SIZE = 464;
    static final int VIEW_SIZE = 260;
    static final int TERRAIN_SIZE = 72;
    static final int SECTION_SIZE = 536;
    static final int LAYER_SIZE = 160;
    private static final int TERRAIN = FRAME_SIZE;
    private static final int SECTIONS = TERRAIN + TERRAIN_SIZE;

    private final DrawWriter draws = new DrawWriter();
    private Arena arena;
    private MemorySegment data;
    private int capacity;
    private int count;
    private long faceCount;
    private long section;
    private int layers;
    private Atlases atlases;

    public record Atlases(long block, long normal, long specular, int width, int height, int mipLevels) {
    }

    public void begin(long frameIndex, long epoch, int maxSections, Atlases atlas, long lightmap) {
        if (maxSections < 0) {
            throw new IllegalArgumentException("Negative section capacity");
        }
        long required = SECTIONS + (long) maxSections * SECTION_SIZE;
        if (data == null || required > data.byteSize()) {
            close();
            arena = Arena.ofShared();
            data = arena.allocate(Math.max(4096, Long.highestOneBit(required - 1) * 2), 8);
        }
        atlases = atlas;
        draws.reset();
        capacity = maxSections;
        count = 0;
        faceCount = 0;
        section = 0;
        data.asSlice(0, SECTIONS).fill((byte) 0);
        data.set(JAVA_INT, 0, FRAME_SIZE);
        data.set(JAVA_INT, 4, 1);
        data.set(JAVA_LONG, 8, frameIndex);
        data.set(JAVA_LONG, 16, epoch);
        data.set(ADDRESS, 304, data.asSlice(TERRAIN, TERRAIN_SIZE));
        data.set(JAVA_INT, TERRAIN, TERRAIN_SIZE);
        data.set(JAVA_LONG, TERRAIN + 8, atlas.block());
        data.set(JAVA_LONG, TERRAIN + 16, lightmap);
        data.set(ADDRESS, TERRAIN + 24, data.asSlice(SECTIONS));
        data.set(JAVA_LONG, TERRAIN + 40, atlas.normal());
        data.set(JAVA_LONG, TERRAIN + 48, atlas.specular());
        data.set(JAVA_INT, TERRAIN + 56, atlas.width());
        data.set(JAVA_INT, TERRAIN + 60, atlas.height());
        data.set(JAVA_INT, TERRAIN + 64, atlas.mipLevels());
    }

    /** Three successive column-major 4x4 matrices followed by split position and environment. */
    public void view(float[] matrices, int x, int y, int z, float dx, float dy, float dz,
                     float[] fog, float partialTick, boolean improvedTransparency) {
        data.set(JAVA_INT, 32, VIEW_SIZE);
        MemorySegment.copy(matrices, 0, data, JAVA_FLOAT, 36, 48);
        data.set(JAVA_INT, 228, x);
        data.set(JAVA_INT, 232, y);
        data.set(JAVA_INT, 236, z);
        data.set(JAVA_FLOAT, 240, dx);
        data.set(JAVA_FLOAT, 244, dy);
        data.set(JAVA_FLOAT, 248, dz);
        MemorySegment.copy(fog, 0, data, JAVA_FLOAT, 252, 8);
        data.set(JAVA_FLOAT, 284, partialTick);
        data.set(JAVA_INT, 288, improvedTransparency ? 1 : 0);
    }

    public void section(int x, int y, int z, long fadeStart, float[] bounds) {
        if (count >= capacity) {
            throw new IllegalStateException("Terrain section capacity exceeded");
        }
        section = SECTIONS + (long) count * SECTION_SIZE;
        data.set(JAVA_INT, section, SECTION_SIZE);
        data.set(JAVA_INT, section + 4, x);
        data.set(JAVA_INT, section + 8, y);
        data.set(JAVA_INT, section + 12, z);
        data.set(JAVA_LONG, section + 16, fadeStart);
        MemorySegment.copy(bounds, 0, data, JAVA_FLOAT, section + 24, 6);
        data.set(JAVA_LONG, section + 48, 0);
        layers = 0;
        count++;
    }

    public void layer(int kind, long vertex, long offset, long bytes, long index, long indexOffset,
                      long indexBytes, int faces, int indices, int[] ranges) {
        layer(kind, vertex, offset, bytes, index, indexOffset, indexBytes, faces, indices, ranges, false, DrawWriter.Slice.EMPTY);
    }

    public void compactLayer(int kind, DrawWriter.Slice vertices, DrawWriter.Slice index, DrawWriter.Slice tags,
                             int faces, int indices, int[] ranges) {
        layer(kind, vertices.resource(), vertices.offset(), vertices.bytes(), index.resource(), index.offset(),
                index.bytes(), faces, indices, ranges, true, tags);
    }

    private void layer(int kind, long vertex, long offset, long bytes, long index, long indexOffset,
                       long indexBytes, int faces, int indices, int[] ranges, boolean compact, DrawWriter.Slice tags) {
        if (section == 0 || layers >= 3) {
            throw new IllegalStateException("Missing section or too many layers");
        }
        faceCount += faces;
        long base = section + 56 + (long) layers * LAYER_SIZE;
        data.set(JAVA_INT, base, LAYER_SIZE);
        data.set(JAVA_INT, base + 4, kind);
        data.set(JAVA_LONG, base + 8, vertex);
        data.set(JAVA_LONG, base + 16, offset);
        data.set(JAVA_LONG, base + 24, bytes);
        data.set(JAVA_LONG, base + 32, index);
        data.set(JAVA_LONG, base + 40, indexOffset);
        data.set(JAVA_LONG, base + 48, indexBytes);
        data.set(JAVA_INT, base + 56, faces);
        data.set(JAVA_INT, base + 60, indices);
        data.set(JAVA_INT, base + 64, compact ? 0 : Math.toIntExact(offset / 16));
        data.set(JAVA_INT, base + 68, compact ? 0 : Math.toIntExact(offset / 16 + faces * 2L));
        MemorySegment.copy(ranges, 0, data, JAVA_INT, base + 72, 14);
        data.set(JAVA_INT, base + 128, compact ? 1 : 0);
        data.set(JAVA_INT, base + 132, 0);
        tags.put(data, base + 136);
        data.set(JAVA_INT, section + 48, ++layers);
    }

    public long faces() {
        return faceCount;
    }

    public int sections() {
        return count;
    }

    public Atlases atlases() {
        return atlases;
    }

    public DrawWriter draws() {
        return draws;
    }

    public void worldProjection(DrawWriter.Slice projection) {
        projection.put(data, 408);
    }

    public void viewModel(float[] projection) {
        data.set(JAVA_INT, 300, 1);
        MemorySegment.copy(projection, 0, data, JAVA_FLOAT, 312, 16);
    }

    public void worldExtracted() {
        draws.finish(data);
        data.set(JAVA_INT, TERRAIN + 4, count);
        data.set(JAVA_LONG, TERRAIN + 32, (long) count * SECTION_SIZE);
        data.set(JAVA_INT, 24, 1);
    }

    public enum TerrainUploadPhase {
        POST_WORLD(1), PRE_WORLD(2);

        private final int code;

        TerrainUploadPhase(int code) {
            this.code = code;
        }
    }

    public void terrainUpload(TerrainUploadPhase phase) {
        data.set(JAVA_INT, 28, phase.code);
    }

    MemorySegment packet() {
        return data;
    }

    @Override
    public void close() {
        draws.close();
        if (arena != null) {
            arena.close();
            arena = null;
            data = null;
        }
    }
}
