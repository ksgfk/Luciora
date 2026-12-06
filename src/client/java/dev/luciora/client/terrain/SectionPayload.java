package dev.luciora.client.terrain;

/** One adopted compiled section; all nonempty layers share its residency transition. */
public final class SectionPayload {
    public final long epoch;
    public final MeshPayload[] layers;
    public final long vertexBytes;
    public long uploadedEpoch, stagedFrame, lastActiveFrame, sectionKey, dirtyIndexFrame;
    int instanceSlot = -1;
    int capturedSlot = -1;
    MeshPayload.IndexSnapshot uploadedIndices;
    public SectionPayload(long epoch, MeshPayload... layers) {
        this(ordered(epoch, layers), epoch);
    }

    /** Adopts the compiler's exclusive array in material order. */
    public static SectionPayload adopt(long epoch, MeshPayload[] layers) {
        return new SectionPayload(layers, epoch);
    }

    private static MeshPayload[] ordered(long epoch, MeshPayload[] input) {
        var ordered = new MeshPayload[3];
        for (var layer : input) {
            if (layer == null)
                continue;
            if (layer.epoch != epoch || ordered[layer.mode] != null)
                throw new IllegalArgumentException("Invalid section layers");
            ordered[layer.mode] = layer;
        }
        return ordered;
    }

    private SectionPayload(MeshPayload[] layers, long epoch) {
        this.epoch = epoch;
        this.layers = layers;
        if (layers.length != 3)
            throw new IllegalArgumentException("Invalid terrain layer count");
        long bytes = 0;
        for (int i = 0; i < layers.length; ++i) {
            var layer = layers[i];
            if (layer != null) {
                if (layer.epoch != epoch || layer.mode != i)
                    throw new IllegalArgumentException("Invalid section layers");
                bytes += layer.vertexBytes();
            }
        }
        vertexBytes = bytes;
    }
    long uploadBytes(MeshPayload.IndexSnapshot indices) {
        return vertexBytes + (indices == null ? 0 : indices.byteSize());
    }
    boolean hasVertices() {
        if (vertexBytes <= 0)
            return false;
        for (var layer : layers)
            if (layer != null && !layer.hasVertices())
                return false;
        return true;
    }
    /** Requests release of upload storage. Outstanding pins stay readable until their final unpin. */
    public void releaseBuffers() {
        for (var layer : layers) {
            if (layer == null)
                continue;
            layer.releaseVertices();
            var idx = layer.indices;
            if (idx != null)
                idx.releaseBuffer();
        }
    }
}
