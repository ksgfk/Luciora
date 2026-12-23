package dev.luciora.diagnostics;

import java.lang.foreign.MemorySegment;

/** Zero-allocation static mount point for optional runtime instrumentation. */
public final class LucioraTelemetry {
    public enum TapeRecycle {
        POOLED, FULL, BYTES, REFERENCES
    }

    public interface TelemetryListener {
        default void onTapeRecycle(TapeRecycle result) {
        }

        default boolean isMeasuring() {
            return false;
        }

        default void onMappedWrites(int writeSourceOrdinal, long bytes) {
        }

        /** Staging and publication can run on multiple mesh workers. */
        default void onTerrainStaged(long bytes, long reserveNs, long copyNs, boolean pooled, long poolBytes) {
        }

        default void onTerrainLock(boolean drain, long waitNs) {
        }

        default void onTerrainWrite(long elapsedNs) {
        }

        default void onTerrainIndices(long indexBytes, long orderBytes, long elapsedNs) {
        }

        default void onTerrainReleased(long bytes, long elapsedNs, boolean closedArena) {
        }

        default void onPresentedFrames(long count) {
        }

        default long syncWaitStart() {
            return 0L;
        }

        default void syncWaitEnd(long startedNs) {
        }

        default void onBatchSubmitted(Object renderer, long sequence, long javaPrepareNs, long nativeCallNs) {
        }

        default void retired(MemorySegment record) {
        }

        default void pass(String name, long ns) {
        }

        default void onPipelineSelected(Object renderPipeline) {
        }
    }

    private static volatile TelemetryListener listener;

    private LucioraTelemetry() {
    }

    public static void setListener(TelemetryListener next) {
        listener = next;
    }

    public static TelemetryListener listener() {
        return listener;
    }

    public static boolean isMeasuring() {
        TelemetryListener current = listener;
        return current != null && current.isMeasuring();
    }

    public static void onMappedWrites(int writeSourceOrdinal, long bytes) {
        TelemetryListener current = listener;
        if (current != null) {
            current.onMappedWrites(writeSourceOrdinal, bytes);
        }
    }

    public static void onPresentedFrames(long count) {
        TelemetryListener current = listener;
        if (current != null) {
            current.onPresentedFrames(count);
        }
    }

    public static long syncWaitStart() {
        TelemetryListener current = listener;
        return current != null ? current.syncWaitStart() : 0L;
    }

    public static void syncWaitEnd(long startedNs) {
        TelemetryListener current = listener;
        if (current != null) {
            current.syncWaitEnd(startedNs);
        }
    }

    public static void onBatchSubmitted(Object renderer, long sequence, long javaPrepareNs, long nativeCallNs) {
        TelemetryListener current = listener;
        if (current != null) {
            current.onBatchSubmitted(renderer, sequence, javaPrepareNs, nativeCallNs);
        }
    }

    public static void onPipelineSelected(Object renderPipeline) {
        TelemetryListener current = listener;
        if (current != null) {
            current.onPipelineSelected(renderPipeline);
        }
    }
}
