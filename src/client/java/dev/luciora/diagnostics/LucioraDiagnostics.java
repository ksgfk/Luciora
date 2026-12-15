package dev.luciora.diagnostics;

import java.lang.System.Logger;
import java.lang.System.Logger.Level;

public final class LucioraDiagnostics {
    private static final Logger LOGGER = System.getLogger("Luciora");

    private LucioraDiagnostics() {
    }

    public static void info(String message) {
        LOGGER.log(Level.INFO, message);
    }

    public static void warn(String message, Throwable cause) {
        LOGGER.log(Level.WARNING, message, cause);
    }
}
