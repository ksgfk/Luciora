package dev.luciora.bridge;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_FLOAT;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;

import dev.luciora.diagnostics.SceneTelemetry;

/** One reusable, synchronous ABI packet. All offsets are bytes in luciora/bridge.h. */
public final class SceneFrameWriter implements AutoCloseable {
    static final int FRAME_SIZE = 472;
    static final int VIEW_SIZE = 260;
    static final int TERRAIN_SIZE = 136;
    static final int SECTION_SIZE = 464;
    static final int LAYER_SIZE = 136;
    private static final int TERRAIN = FRAME_SIZE;
    private static final int SECTIONS = TERRAIN + TERRAIN_SIZE;

    private final DrawWriter draws = new DrawWriter();
    private Arena arena;
    private MemorySegment data;
    private int capacity;
    private int count;
    private int upserts;
    private long visible;
    private long frame;
    private long faceCount;
    private long section;
    private int layers;
    private Atlases atlases;

    public record Atlases(long block, long normal, long specular, int width, int height, int mipLevels,
                          long lut, int lutWidth, int lutHeight) {
        public Atlases(long block, long normal, long specular, int width, int height, int mipLevels) {
            this(block, normal, specular, width, height, mipLevels, 0, 0, 0);
        }

        public int capabilities() {
            return (normal == 0 ? 0 : Capabilities.COMPANION_NORMAL)
                    | (specular == 0 ? 0 : Capabilities.COMPANION_SPECULAR)
                    | (lut == 0 ? 0 : Capabilities.ATLAS_MATERIAL_LUT);
        }
    }

    public int terrainFlags() {
        return data.get(JAVA_INT, TERRAIN + 128);
    }

    public int takeoverLevel() {
        return data.get(JAVA_INT, TERRAIN + 132);
    }

    public void terrainCapabilities(int flags, int level) {
        data.set(JAVA_INT, TERRAIN + 128, flags | atlases.capabilities());
        data.set(JAVA_INT, TERRAIN + 132, level);
    }

    public void begin(long frameIndex, long epoch, int maxSections, Atlases atlas, long lightmap) {
        begin(frameIndex, epoch, maxSections, atlas, lightmap, null, 0);
    }

    public void begin(long frameIndex, long epoch, int maxSections, Atlases atlas, long lightmap, int[] removed, int removedCount) {
        if (maxSections < 0 || removedCount < 0) {
            throw new IllegalArgumentException("Negative section capacity");
        }
        visible = SECTIONS + (long) maxSections * SECTION_SIZE;
        long removals = visible + maxSections * 4L;
        reserve(removals + removedCount * 4L);
        atlases = atlas;
        draws.reset();
        capacity = maxSections;
        count = 0;
        upserts = 0;
        frame = frameIndex;
        faceCount = 0;
        section = 0;
        data.asSlice(0, SECTIONS).fill((byte) 0);
        data.set(JAVA_INT, 0, FRAME_SIZE);
        data.set(JAVA_INT, 4, 1);
        data.set(JAVA_LONG, 8, frameIndex);
        data.set(JAVA_LONG, 16, epoch);
        data.set(ADDRESS, 304, data.asSlice(TERRAIN, TERRAIN_SIZE));
        data.set(JAVA_INT, 464, SceneTelemetry.VERIFY ? 1 : 0);
        terrain(atlas, lightmap, removed, removedCount, removals);
    }

    private void reserve(long required) {
        if (data == null || required > data.byteSize()) {
            if (arena != null) {
                arena.close();
            }
            arena = Arena.ofShared();
            data = arena.allocate(Math.max(4096, Long.highestOneBit(required - 1) * 2), 8);
        }
    }

    private void terrain(Atlases atlas, long lightmap, int[] removed, int removedCount, long removals) {
        data.set(JAVA_INT, TERRAIN, TERRAIN_SIZE);
        data.set(JAVA_LONG, TERRAIN + 8, atlas.block());
        data.set(JAVA_LONG, TERRAIN + 16, lightmap);
        data.set(ADDRESS, TERRAIN + 24, data.asSlice(visible));
        data.set(JAVA_LONG, TERRAIN + 40, atlas.normal());
        data.set(JAVA_LONG, TERRAIN + 48, atlas.specular());
        data.set(JAVA_INT, TERRAIN + 56, atlas.width());
        data.set(JAVA_INT, TERRAIN + 60, atlas.height());
        data.set(JAVA_INT, TERRAIN + 64, atlas.mipLevels());
        data.set(ADDRESS, TERRAIN + 72, data.asSlice(SECTIONS));
        data.set(JAVA_LONG, TERRAIN + 112, atlas.lut());
        data.set(JAVA_INT, TERRAIN + 120, atlas.lutWidth());
        data.set(JAVA_INT, TERRAIN + 124, atlas.lutHeight());
        terrainCapabilities(0, Capabilities.L1_PER_DRAW);
        if (removedCount > 0) {
            MemorySegment.copy(removed, 0, data, JAVA_INT, removals, removedCount);
            data.set(ADDRESS, TERRAIN + 88, data.asSlice(removals));
            data.set(JAVA_LONG, TERRAIN + 96, removedCount * 4L);
            data.set(JAVA_INT, TERRAIN + 104, removedCount);
        }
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

    public long frame() {
        return frame;
    }

    /** Copies the ordered IDs for this view. Offscreen sections stay resident until explicitly removed. */
    public void visibleSections(int[] ids, int length, long faces) {
        if (count != 0 || length < 0 || length > capacity || faces < 0) {
            throw new IllegalArgumentException("Invalid visibility snapshot");
        }
        MemorySegment.copy(ids, 0, data, JAVA_INT, visible, length);
        count = length;
        faceCount = faces;
    }

    public void visibleSection(int id, int faces) {
        if (count >= capacity) {
            throw new IllegalStateException("Visible section capacity exceeded");
        }
        data.set(JAVA_INT, visible + count++ * 4L, id);
        faceCount += faces;
    }

    public void upsertSection(int id, int x, int y, int z, long fadeStart, float[] bounds) {
        if (upserts >= capacity) {
            throw new IllegalStateException("Terrain section capacity exceeded");
        }
        section = SECTIONS + (long) upserts * SECTION_SIZE;
        data.set(JAVA_INT, section, SECTION_SIZE);
        data.set(JAVA_INT, section + 4, x);
        data.set(JAVA_INT, section + 8, y);
        data.set(JAVA_INT, section + 12, z);
        data.set(JAVA_LONG, section + 16, fadeStart);
        MemorySegment.copy(bounds, 0, data, JAVA_FLOAT, section + 24, 6);
        data.set(JAVA_INT, section + 48, 0);
        data.set(JAVA_INT, section + 52, id);
        layers = 0;
        upserts++;
    }

    public void layer(int kind, long vertex, long offset, long bytes, long index, long indexOffset,
                      long indexBytes, int faces, int indices, int[] ranges) {
        long base = header(kind, vertex, offset, bytes, index, indexOffset, indexBytes, faces, indices, ranges);
        data.set(JAVA_INT, base + 64, Math.toIntExact(offset / 16));
        data.set(JAVA_INT, base + 68, Math.toIntExact(offset / 16 + faces * 2L));
        data.set(JAVA_LONG, base + 128, 0);
    }

    private long header(int kind, long vertex, long offset, long bytes, long index, long indexOffset,
                        long indexBytes, int faces, int indices, int[] ranges) {
        if (section == 0 || layers >= 3) {
            throw new IllegalStateException("Missing section or too many layers");
        }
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
        MemorySegment.copy(ranges, 0, data, JAVA_INT, base + 72, 14);
        data.set(JAVA_INT, section + 48, ++layers);
        return base;
    }

    public long faces() {
        return faceCount;
    }

    public long epoch() {
        return data.get(JAVA_LONG, 16);
    }

    /** Borrowed until the next begin. The receiving tape copies only live rows. */
    public MemorySegment worldView() {
        return data.asSlice(32, VIEW_SIZE);
    }

    public MemorySegment updates() {
        return data.asSlice(SECTIONS, upserts * (long) SECTION_SIZE);
    }

    public MemorySegment visibleIds() {
        return data.asSlice(visible, count * 4L);
    }

    public MemorySegment removedIds() {
        return data.asSlice(visible + capacity * 4L, data.get(JAVA_LONG, TERRAIN + 96));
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
        data.set(JAVA_LONG, TERRAIN + 32, count * 4L);
        data.set(JAVA_INT, TERRAIN + 68, upserts);
        data.set(JAVA_LONG, TERRAIN + 80, (long) upserts * SECTION_SIZE);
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
