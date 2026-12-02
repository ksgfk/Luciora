package dev.raynium.bridge;

import java.util.Objects;
import java.util.function.BooleanSupplier;

/** Borrowed window and display handles. Evaluate presentability on the SDL owner thread before submission. */
public record NativeSurface(Type type, long display, long window, BooleanSupplier presentable) {
    public enum Type {
        WIN32(1),
        X11(2),
        WAYLAND(3),
        XLIB(4);
        final int value;
        Type(int value) {
            this.value = value;
        }
    }

    public NativeSurface {
        Objects.requireNonNull(type);
        Objects.requireNonNull(presentable);
        if (window == 0 || (type == Type.WIN32) != (display == 0) || ((type == Type.X11 || type == Type.XLIB) && (window >>> 32) != 0))
            throw new IllegalArgumentException("Invalid borrowed " + type + " surface handles");
    }
}
