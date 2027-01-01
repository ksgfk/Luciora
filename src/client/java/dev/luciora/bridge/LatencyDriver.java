package dev.luciora.bridge;

import dev.luciora.diagnostics.LatencyCollector;

public interface LatencyDriver {
    int OK = 0;
    int UNSUPPORTED = 1;
    int INVALID_ARGUMENT = 2;
    int TIMEOUT = 3;
    int DEVICE_LOST = 4;
    int ERROR = 5;

    enum Marker {
        SIMULATION_START, SIMULATION_END, RENDER_START, RENDER_END, PRESENT_START, PRESENT_END, INPUT_SAMPLE, TRIGGER_FLASH
    }

    record Pacing(int reflexMode, int minimumIntervalUs, boolean vsync, long waitTimeoutMs) {
        public static final long DEFAULT_TIMEOUT_MS = 100L;

        public static Pacing unpaced(boolean vsync) {
            return new Pacing(0, 0, vsync, DEFAULT_TIMEOUT_MS);
        }
    }

    record BeginResult(int status, long frameId, boolean paced) {}

    BeginResult beginFrame(long surface, Pacing pacing);
    int mark(long surface, long frameId, Marker marker);
    int collect(long surface, long generation, LatencyCollector collector);
}
