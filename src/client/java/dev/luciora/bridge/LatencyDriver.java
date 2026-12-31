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

    int mode(long chain, boolean enabled, boolean boost, int intervalUs);
    int sleep(long chain, long timeoutNs);
    int mark(long chain, long frame, Marker marker);
    int collect(long chain, long generation, LatencyCollector collector);
}
