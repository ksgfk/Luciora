package dev.luciora.diagnostics;

import java.lang.System.Logger;
import java.lang.System.Logger.Level;
import java.util.concurrent.atomic.AtomicReference;

public final class LucioraDiagnostics {
    @FunctionalInterface
    public interface Sink {
        void log(boolean warning, String message, Throwable cause);
    }

    private static final Logger FALLBACK = System.getLogger("Luciora");
    private static final AtomicReference<Sink> SINK = new AtomicReference<>();

    private LucioraDiagnostics() {}

    /**
     * Registers or clears (when {@code null}) the diagnostics log sink.
     * Unregistered messages fall back to {@link System#getLogger(String)}.
     */
    public static Sink register(Sink sink) {
        return SINK.getAndSet(sink);
    }

    public static Sink sink() {
        return SINK.get();
    }

    public static void info(String message) {
        Sink sink = SINK.get();
        if (sink != null) {
            sink.log(false, message, null);
        } else {
            FALLBACK.log(Level.INFO, message);
        }
    }

    public static void warn(String message) {
        warn(message, null);
    }

    public static void warn(String message, Throwable cause) {
        Sink sink = SINK.get();
        if (sink != null) {
            sink.log(true, message, cause);
        } else if (cause != null) {
            FALLBACK.log(Level.WARNING, message, cause);
        } else {
            FALLBACK.log(Level.WARNING, message);
        }
    }
}
