package dev.luciora.bridge;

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

    enum LowLatencyMode {
        DISABLED(0), REFLEX_OFF(1), REFLEX_ON(2), REFLEX_BOOST(3);

        final int id;
        LowLatencyMode(int id) { this.id = id; }
    }

    record Pacing(LowLatencyMode reflexMode, int minimumIntervalUs, boolean vsync, long waitTimeoutMs) {
        public static Pacing unpaced(boolean vsync) {
            return new Pacing(LowLatencyMode.DISABLED, 0, vsync, 0);
        }
    }

    record BeginResult(int status, long frameId, boolean paced) {}

    record Timing(long frame, long input, long simulationStart, long simulationEnd, long submitStart, long submitEnd,
                  long presentStart, long presentEnd, long driverStart, long driverEnd, long queueStart, long queueEnd,
                  long gpuStart, long gpuEnd) {}

    @FunctionalInterface
    interface TimingSink {
        void accept(long generation, Timing timing);
    }

    BeginResult beginFrame(long surface, Pacing pacing);
    void cancelFrame(long surface);
    int mark(long surface, long frameId, Marker marker);
    int collect(long surface, long generation, TimingSink sink);
}
