package dev.luciora.client.terrain;

import dev.luciora.diagnostics.LucioraDiagnostics;
import it.unimi.dsi.fastutil.ints.Int2ObjectOpenHashMap;
import java.util.ArrayList;
import java.util.BitSet;
import java.util.Queue;
import java.util.function.Consumer;

/**
 * Per-GraphStorage incremental propagation state:
 * - Re-enqueues already-visited nodes when a new source direction bit is added (P1-01).
 * - Tracks reverse dependencies for distant culling checks and wakes waiters when the
 *   missing intermediate section enters the graph, discarding all state on graph reset (P1-02).
 */
public final class SectionOcclusionFix {
    public static final int PARTIAL_WAKE_BUDGET = 1024;
    private static volatile boolean enabled = true;

    private SectionOcclusionFix() {
    }

    public static boolean enabled() {
        return enabled;
    }

    public static void disable(String reason) {
        if (enabled) {
            enabled = false;
            LucioraDiagnostics.info("SectionOcclusionGraph incremental propagation fix disabled: " + reason);
        }
    }

    public interface Storage<N> {
        Dependencies<N> luciora$dependencies();
    }

    public static final class Dependencies<N> {
        private final Int2ObjectOpenHashMap<ArrayList<Waiter<N>>> waiters = new Int2ObjectOpenHashMap<>();
        private final BitSet queued = new BitSet();
        private N activeNode;
        private int activeIndex = -1;
        private Queue<N> activeQueue;
        private Consumer<N> overflow;
        private int wakeBudget = Integer.MAX_VALUE;
        private int woken;

        private record Waiter<N>(N node, int index) {
        }

        public void beginRun(Queue<N> queue, Iterable<Integer> initialIndices, Consumer<N> overflowConsumer, int budget) {
            queued.clear();
            for (int index : initialIndices) {
                if (index >= 0) {
                    queued.set(index);
                }
            }
            activeNode = null;
            activeIndex = -1;
            activeQueue = queue;
            overflow = overflowConsumer;
            wakeBudget = budget;
            woken = 0;
        }

        public void endRun() {
            queued.clear();
            activeNode = null;
            activeIndex = -1;
            activeQueue = null;
            overflow = null;
            wakeBudget = Integer.MAX_VALUE;
            woken = 0;
        }

        public void onPoll(N node, int sectionIndex) {
            activeNode = node;
            activeIndex = sectionIndex;
            if (sectionIndex >= 0) {
                queued.clear(sectionIndex);
            }
        }

        public void onQueueAdd(int sectionIndex) {
            if (sectionIndex >= 0) {
                queued.set(sectionIndex);
            }
        }

        public void waitFor(int dependencyIndex) {
            if (activeNode == null || activeIndex < 0 || dependencyIndex < 0) {
                return;
            }
            var list = waiters.computeIfAbsent(dependencyIndex, ignored -> new ArrayList<>(2));
            for (int i = 0; i < list.size(); i++) {
                if (list.get(i).node == activeNode) {
                    return;
                }
            }
            list.add(new Waiter<>(activeNode, activeIndex));
        }

        public boolean enqueueIfAbsent(N node, int sectionIndex) {
            if (activeQueue == null || node == null || sectionIndex < 0 || queued.get(sectionIndex)) {
                return false;
            }
            queued.set(sectionIndex);
            activeQueue.add(node);
            return true;
        }

        public void wakeWaiters(int sectionIndex) {
            if (sectionIndex < 0 || waiters.isEmpty()) {
                return;
            }
            var list = waiters.remove(sectionIndex);
            if (list == null) {
                return;
            }
            for (int i = 0; i < list.size(); i++) {
                var waiter = list.get(i);
                if (woken < wakeBudget) {
                    if (enqueueIfAbsent(waiter.node, waiter.index)) {
                        woken++;
                    }
                } else if (overflow != null) {
                    overflow.accept(waiter.node);
                } else {
                    enqueueIfAbsent(waiter.node, waiter.index);
                }
            }
        }

        public int pendingDependencyCount() {
            return waiters.size();
        }
    }
}
