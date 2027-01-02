package dev.luciora.bridge;

import java.lang.foreign.MemoryLayout;
import java.lang.foreign.MemorySegment;

import static java.lang.foreign.MemoryLayout.sequenceLayout;
import static java.lang.foreign.MemoryLayout.structLayout;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

public final class ResourceLayouts {
    private ResourceLayouts() {}

    public enum TextureKind {
        IMAGE(0), CUBE(1), ATLAS(2);

        private final int flags;
        TextureKind(int flags) { this.flags = flags; }
    }

    public record ResourceStats(long textures, long views, long pendingUploads, long pendingBytes,
                                long recordedUploads, long droppedUploads, long automaticFlushes, long peakStagingBytes, long peakStagingCapacity) {}
    static final MemoryLayout TEXTURE_DESC = structLayout(JAVA_INT, JAVA_INT, JAVA_INT, JAVA_INT, JAVA_INT, JAVA_INT);
    static final MemoryLayout VIEW_DESC = structLayout(JAVA_INT, JAVA_INT, JAVA_INT, JAVA_INT);
    static final MemoryLayout REGION = structLayout(JAVA_INT, JAVA_INT, JAVA_INT, JAVA_INT, JAVA_INT, JAVA_INT);
    static final MemoryLayout RESOURCE_STATS = sequenceLayout(9, JAVA_LONG);

    static void writeTexture(MemorySegment textureDesc, int width, int height, int layers, int mips, boolean singleChannel, TextureKind kind) {
        textureDesc.set(JAVA_INT, 0, width);
        textureDesc.set(JAVA_INT, 4, height);
        textureDesc.set(JAVA_INT, 8, layers);
        textureDesc.set(JAVA_INT, 12, mips);
        textureDesc.set(JAVA_INT, 16, singleChannel ? 1 : 0);
        textureDesc.set(JAVA_INT, 20, kind.flags);
    }

    static void writeView(MemorySegment viewDesc, int baseMip, int mipCount, int baseLayer, int layerCount) {
        viewDesc.set(JAVA_INT, 0, baseMip);
        viewDesc.set(JAVA_INT, 4, mipCount);
        viewDesc.set(JAVA_INT, 8, baseLayer);
        viewDesc.set(JAVA_INT, 12, layerCount);
    }

    static void writeRegion(MemorySegment dst, int mip, int layer, int x, int y, int width, int height) {
        dst.set(JAVA_INT, 0, mip);
        dst.set(JAVA_INT, 4, layer);
        dst.set(JAVA_INT, 8, x);
        dst.set(JAVA_INT, 12, y);
        dst.set(JAVA_INT, 16, width);
        dst.set(JAVA_INT, 20, height);
    }

    static ResourceStats decodeStats(MemorySegment data) {
        return new ResourceStats(data.get(JAVA_LONG, 0), data.get(JAVA_LONG, 8), data.get(JAVA_LONG, 16), data.get(JAVA_LONG, 24),
                data.get(JAVA_LONG, 32), data.get(JAVA_LONG, 40), data.get(JAVA_LONG, 48), data.get(JAVA_LONG, 56),
                data.get(JAVA_LONG, 64));
    }
}
