package dev.luciora.harness.benchmark;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertTrue;

import it.unimi.dsi.fastutil.longs.Long2IntOpenHashMap;
import it.unimi.dsi.fastutil.longs.LongOpenHashSet;

import net.minecraft.core.SectionPos;
import org.junit.jupiter.api.Test;

final class CompletenessTrackerTest {
    private static LongOpenHashSet setOf(long... nodes) {
        return new LongOpenHashSet(nodes);
    }

    private static Long2IntOpenHashMap layersOf(long[] nodes, int[] masks) {
        var map = new Long2IntOpenHashMap(nodes.length);
        for (int i = 0; i < nodes.length; i++) {
            map.put(nodes[i], masks[i]);
        }
        return map;
    }

    @Test
    void detectsEqualCountMemberSwapsAndPreservesInitialMissingList() {
        long a = SectionPos.asLong(-58, 10, -22);
        long b = SectionPos.asLong(-59, 10, -22);
        long c = SectionPos.asLong(-60, 10, -22);
        long d = SectionPos.asLong(-61, 10, -22);

        // Equal-count member swap: {a, b} -> {a, c} has size 2 before and after, yet diff catches swap.
        var swap = CompletenessTracker.diff(setOf(a, b), setOf(a, c));
        assertTrue(swap.changed());
        assertTrue(swap.memberSwap());
        assertArrayEquals(new long[] {c}, swap.added());
        assertArrayEquals(new long[] {b}, swap.removed());

        var tracker = new CompletenessTracker();
        var ab = layersOf(new long[] {a, b}, new int[] {1, 1});
        var initial = new CompletenessTracker.StageSnapshot(
            setOf(a, b), setOf(a, b), setOf(a, b), setOf(a, b),
            ab, ab, ab, ab, 0);
        tracker.begin(initial, 100L, 1_000_000L);

        // Pass 1 discovers missing section c (published) and d (candidate air).
        var abc = layersOf(new long[] {a, b, c}, new int[] {1, 1, 1});
        var pass1 = new CompletenessTracker.StageSnapshot(
            setOf(a, b, c, d), setOf(a, b, c, d), setOf(a, b, c, d), setOf(a, b, c, d),
            abc, abc, abc, abc, 0);
        assertFalse(tracker.recordPass(pass1, 102L));

        // Pass 2 finds no further changes -> converges, while pass 1's initialMissing counts & coordinates remain preserved!
        assertTrue(tracker.recordPass(pass1, 102L));
        var report = tracker.finish(2_500_000L, 102L, true, 0);

        assertTrue(report.converged());
        assertEquals(2, report.passes());
        assertEquals(2L, report.extraBuilds());
        assertEquals(2, report.initialMissingCandidates());
        assertEquals(1, report.initialMissingPublished());
        assertEquals(0, report.initialRemovedCandidates());
        assertEquals(1, report.initialMissingSample().size());
        assertArrayEquals(new int[] {-60, 10, -22}, report.initialMissingSample().getFirst());
        assertEquals(1.5, report.convergenceWallMs(), 1e-6);
        assertEquals(0, report.finalMismatches().publishedNotVisible());
        assertEquals(0, report.finalMismatches().visibleNotDrawn());
        assertFalse(report.passesGate(true, false));
    }

    @Test
    void rejectsPartialLayerDropOnMultiLayerSectionAndDroppedUnmanagedLayer() {
        long a = SectionPos.asLong(0, 4, 0);
        long b = SectionPos.asLong(1, 4, 0);

        // Section a has BOTH SOLID(1) and TRANSLUCENT(4) -> mask 5.
        // If managedMask=5 and only SOLID(1) rendered, section a is missing TRANSLUCENT!
        var drawnManaged = CompletenessTracker.computeDrawn(new long[] {a}, new int[] {5}, 1, 5, 1, new int[3]);
        assertEquals(1, drawnManaged.get(a));

        var vis = layersOf(new long[] {a}, new int[] {5});
        var snapshotManaged = new CompletenessTracker.StageSnapshot(
            setOf(a), setOf(a), setOf(a), setOf(a), vis, vis, vis, drawnManaged, 0);
        var mismatchesManaged = CompletenessTracker.stageMismatches(snapshotManaged);
        assertEquals(1, mismatchesManaged.visibleNotDrawn());
        assertEquals(1, mismatchesManaged.visibleLayersNotDrawn());
        assertTrue(mismatchesManaged.hasAny());

        // Unmanaged path: section a has SOLID(1)|CUTOUT(2) (mask 3), b has CUTOUT(2).
        // Expected unmanaged counts: SOLID=1, CUTOUT=2. If only 1 CUTOUT draw submitted, CUTOUT is incomplete!
        var drawnUnmanaged = CompletenessTracker.computeDrawn(
            new long[] {a, b}, new int[] {3, 2}, 2, 0, 0, new int[] {1, 1, 0});
        assertEquals(1, drawnUnmanaged.get(a));
        assertFalse(drawnUnmanaged.containsKey(b));

        var visTwo = layersOf(new long[] {a, b}, new int[] {3, 2});
        var snapshotUnmanaged = new CompletenessTracker.StageSnapshot(
            setOf(a, b), setOf(a, b), setOf(a, b), setOf(a, b), visTwo, visTwo, visTwo, drawnUnmanaged, 0);
        var mismatchesUnmanaged = CompletenessTracker.stageMismatches(snapshotUnmanaged);
        assertEquals(2, mismatchesUnmanaged.visibleNotDrawn());
        assertEquals(2, mismatchesUnmanaged.visibleLayersNotDrawn());
        assertTrue(mismatchesUnmanaged.hasAny());
    }

    @Test
    void gateBlocksCandidatesUncompiledVisibleNotPublishedAndInvalidVisibleIds() {
        long a = SectionPos.asLong(0, 4, 0);
        long b = SectionPos.asLong(1, 4, 0);
        var onlyA = layersOf(new long[] {a}, new int[] {1});
        var both = layersOf(new long[] {a, b}, new int[] {1, 1});

        // Counterexample: converged=true, initialMissingPublished=0, candidatesUncompiled=1, visibleNotDrawn=0.
        var uncompiled = new CompletenessTracker.StageSnapshot(
            setOf(a, b), setOf(a), setOf(a), setOf(a), onlyA, onlyA, onlyA, onlyA, 0);
        var tracker1 = new CompletenessTracker();
        tracker1.begin(uncompiled, 10L, 0L);
        assertTrue(tracker1.recordPass(uncompiled, 10L));
        var report1 = tracker1.finish(1_000_000L, 10L, true, 0);
        assertTrue(report1.converged());
        assertEquals(0, report1.initialMissingPublished());
        assertEquals(1, report1.finalMismatches().candidatesUncompiled());
        assertEquals(0, report1.finalMismatches().visibleNotDrawn());
        assertFalse(report1.passesGate(true, false));
        assertFalse(report1.passesGate(false, false));

        // visibleNotPublished > 0 MUST fail gate.
        var extraVisible = new CompletenessTracker.StageSnapshot(
            setOf(a), setOf(a), setOf(a), setOf(a), onlyA, both, both, both, 0);
        var tracker2 = new CompletenessTracker();
        tracker2.begin(extraVisible, 10L, 0L);
        assertTrue(tracker2.recordPass(extraVisible, 10L));
        var report2 = tracker2.finish(1_000_000L, 10L, true, 0);
        assertEquals(1, report2.finalMismatches().visibleNotPublished());
        assertFalse(report2.passesGate(true, false));

        // invalidVisibleIds > 0 MUST fail gate.
        var badId = new CompletenessTracker.StageSnapshot(
            setOf(a), setOf(a), setOf(a), setOf(a), onlyA, onlyA, onlyA, onlyA, 1);
        var tracker3 = new CompletenessTracker();
        tracker3.begin(badId, 10L, 0L);
        assertTrue(tracker3.recordPass(badId, 10L));
        var report3 = tracker3.finish(1_000_000L, 10L, true, 0);
        assertEquals(1, report3.finalMismatches().invalidVisibleIds());
        assertFalse(report3.passesGate(true, false));

        // Clean converged snapshot MUST pass gate.
        var clean = new CompletenessTracker.StageSnapshot(
            setOf(a), setOf(a), setOf(a), setOf(a), onlyA, onlyA, onlyA, onlyA, 0);
        var tracker4 = new CompletenessTracker();
        tracker4.begin(clean, 10L, 0L);
        assertTrue(tracker4.recordPass(clean, 10L));
        var report4 = tracker4.finish(1_000_000L, 10L, true, 0);
        assertTrue(report4.passesGate(true, false));
        assertTrue(report4.passesGate(true, true));
    }

    @Test
    void detectsNewLayerPublishedOnExistingSectionAcrossPasses() {
        long a = SectionPos.asLong(0, 4, 0);
        var solidOnly = layersOf(new long[] {a}, new int[] {1});
        var solidAndTranslucent = layersOf(new long[] {a}, new int[] {5});

        var tracker = new CompletenessTracker();
        var s0 = new CompletenessTracker.StageSnapshot(
            setOf(a), setOf(a), setOf(a), setOf(a), solidOnly, solidOnly, solidOnly, solidOnly, 0);
        var s1 = new CompletenessTracker.StageSnapshot(
            setOf(a), setOf(a), setOf(a), setOf(a), solidAndTranslucent, solidAndTranslucent, solidAndTranslucent, solidAndTranslucent, 0);
        tracker.begin(s0, 1L, 0L);
        assertFalse(tracker.recordPass(s1, 1L));
        assertTrue(tracker.recordPass(s1, 1L));
        var report = tracker.finish(1_000_000L, 1L, true, 0);
        assertEquals(1, report.initialMissingPublished());
        assertFalse(report.passesGate(true, false));
    }
}
