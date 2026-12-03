package dev.raynium.bridge;

import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.util.Objects;
/** The native surface is borrowed. Close this output before its renderer and before destroying the window. */
public final class NativeSwapchain implements AutoCloseable {
    public enum PresentMode { IMMEDIATE,
                              FIFO }
    final NativeRenderer owner;
    private final NativeSurface surface;
    MemorySegment handle = MemorySegment.NULL;
    NativeSwapchain(NativeRenderer owner, NativeSurface surface) {
        this.owner = owner;
        this.surface = Objects.requireNonNull(surface);
    }
    static MemorySegment descriptor(Arena arena, NativeSurface surface, int width, int height, PresentMode mode) {
        var desc = arena.allocate(40, 8);
        desc.set(JAVA_INT, 0, 40);
        desc.set(JAVA_INT, 4, width);
        desc.set(JAVA_INT, 8, height);
        desc.set(JAVA_INT, 12, Objects.requireNonNull(mode).ordinal());
        desc.set(JAVA_INT, 16, surface.type().value);
        desc.set(JAVA_INT, 20, 0);
        desc.set(JAVA_LONG, 24, surface.display());
        desc.set(JAVA_LONG, 32, surface.window());
        return desc;
    }
    public boolean isPresentable() {
        return surface.presentable().getAsBoolean();
    }
    public void resize(int width, int height, PresentMode mode) {
        checkOpen();
        try (var scratch = Arena.ofConfined()) {
            var configuration = descriptor(scratch, surface, width, height, mode);
            try {
                NativeBindings.call(owner.bindings.resizeSwapchain, "resize swapchain", handle, configuration);
            } catch (IllegalStateException failed) {
                owner.pollCompleted();
                throw failed;
            }
            owner.configuredSurface();
        }
    }
    public void checkRecordingOwner(NativeRenderer renderer) {
        checkOpen();
        if (owner != renderer)
            throw new IllegalArgumentException("Swapchain belongs to another renderer");
    }
    void checkOpen() {
        owner.checkOpen();
        if (handle.equals(MemorySegment.NULL))
            throw new IllegalStateException("Swapchain is closed");
    }
    @Override
    public void close() {
        owner.checkThread();
        if (handle.equals(MemorySegment.NULL))
            return;
        NativeBindings.call(owner.bindings.destroySwapchain, "destroy swapchain", handle);
        handle = MemorySegment.NULL;
        owner.swapchain = null;
    }
}
