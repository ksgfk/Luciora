package dev.luciora.client.rhi;

import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.util.Objects;

/**
 * Borrowed window and display handles. Evaluate presentability on the SDL owner thread before submission.
 */
public record NativeSurface(Type type, long display, long window) {
    public enum Type {
        WIN32(1),
        WAYLAND(3),
        XLIB(4);
        final int value;

        Type(int value) {
            this.value = value;
        }
    }

    void write(MemorySegment descriptor) {
        descriptor.set(ValueLayout.JAVA_INT, 0, type.value);
        descriptor.set(ValueLayout.JAVA_INT, 4, 0);
        descriptor.set(ValueLayout.JAVA_LONG, 8, display);
        descriptor.set(ValueLayout.JAVA_LONG, 16, window);
    }

    public NativeSurface {
        Objects.requireNonNull(type);
        if (window == 0 || (type == Type.WIN32) != (display == 0) || (type == Type.XLIB && (window >>> 32) != 0))
            throw new IllegalArgumentException("Invalid borrowed " + type + " surface handles");
    }
}
