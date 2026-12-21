package dev.luciora.client.rhi;

/** A renderer-owned reference to one mounted material version. Recorded batches retain their own references. */
public final class NativeMaterial implements AutoCloseable {
    private final NativeRenderer owner;
    private final long handle;
    private long lastTape;
    private int recordings;
    private boolean closed;

    NativeMaterial(NativeRenderer owner, long handle) {
        this.owner = owner;
        this.handle = handle;
    }

    public long recordingHandle(NativeRenderer renderer) {
        owner.checkOpen();
        if (closed)
            throw new IllegalStateException("Material is closed");
        if (owner != renderer)
            throw new IllegalArgumentException("Material belongs to a different renderer");
        return handle;
    }

    public boolean retainRecording(long tape) {
        owner.checkOpen();
        if (closed)
            throw new IllegalStateException("Material is closed");
        if (tape == lastTape)
            return false;
        recordings = Math.incrementExact(recordings);
        lastTape = tape;
        return true;
    }

    public void releaseRecording() {
        owner.checkThread();
        if (recordings <= 0)
            throw new IllegalStateException("Unbalanced material recording reference");
        if (--recordings == 0 && closed)
            owner.destroyMaterial(handle);
    }

    @Override
    public void close() {
        owner.checkThread();
        if (closed)
            return;
        if (recordings == 0)
            owner.destroyMaterial(handle);
        closed = true;
    }
}
