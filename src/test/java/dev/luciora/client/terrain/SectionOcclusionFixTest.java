package dev.luciora.client.terrain;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.List;

import org.junit.jupiter.api.Test;

final class SectionOcclusionFixTest {
    @Test
    void reEnqueuesVisitedNodeOnNewSourceDirectionWithoutDuplicatingQueuedEntries() {
        var deps = new SectionOcclusionFix.Dependencies<String>();
        var queue = new ArrayDeque<String>();
        queue.add("A");
        deps.beginRun(queue, List.of(0), null, Integer.MAX_VALUE);

        String polled = queue.poll();
        deps.onPoll(polled, 0);
        // Already visited node B (index 1) receives a new source direction: enqueue once, dedup second call.
        assertTrue(deps.enqueueIfAbsent("B", 1));
        assertFalse(deps.enqueueIfAbsent("B", 1));
        assertEquals(List.of("B"), List.copyOf(queue));

        // After polling B, another later direction can re-enqueue B again.
        String polledB = queue.poll();
        deps.onPoll(polledB, 1);
        assertTrue(deps.enqueueIfAbsent("B", 1));
        assertEquals(List.of("B"), List.copyOf(queue));
        deps.endRun();
    }

    @Test
    void reverseDependenciesWakeWaitersAndDiscardOnNewGraphStorage() {
        var deps = new SectionOcclusionFix.Dependencies<String>();
        var queue = new ArrayDeque<String>();
        deps.beginRun(queue, List.of(), null, Integer.MAX_VALUE);

        // Node A (index 10) depends on missing intermediate section 20 twice (deduped).
        deps.onPoll("A", 10);
        deps.waitFor(20);
        deps.waitFor(20);
        assertEquals(1, deps.pendingDependencyCount());

        // Node B (index 11) also depends on section 20.
        deps.onPoll("B", 11);
        deps.waitFor(20);
        assertEquals(1, deps.pendingDependencyCount());

        // Section 20 finally enters the graph -> wakes both A and B and clears the waiter list.
        deps.wakeWaiters(20);
        assertEquals(0, deps.pendingDependencyCount());
        assertEquals(List.of("A", "B"), List.copyOf(queue));

        // A second wake on 20 is a no-op.
        deps.wakeWaiters(20);
        assertEquals(2, queue.size());
        deps.endRun();

        // A fresh GraphStorage creates an empty Dependencies table, discarding any old waiters.
        var fresh = new SectionOcclusionFix.Dependencies<String>();
        assertEquals(0, fresh.pendingDependencyCount());
    }

    @Test
    void partialWakeBudgetRoutesOverflowWaitersToNextFrameQueue() {
        var deps = new SectionOcclusionFix.Dependencies<String>();
        var queue = new ArrayDeque<String>();
        var overflow = new ArrayList<String>();
        deps.beginRun(queue, List.of(), overflow::add, 2);

        for (int i = 0; i < 4; i++) {
            deps.onPoll("N" + i, i);
            deps.waitFor(99);
        }
        deps.wakeWaiters(99);
        assertEquals(List.of("N0", "N1"), List.copyOf(queue));
        assertEquals(List.of("N2", "N3"), overflow);
        deps.endRun();
    }
}
