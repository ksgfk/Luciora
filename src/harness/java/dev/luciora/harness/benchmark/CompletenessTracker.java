package dev.luciora.harness.benchmark;

import it.unimi.dsi.fastutil.longs.Long2IntMap;
import it.unimi.dsi.fastutil.longs.Long2IntOpenHashMap;
import it.unimi.dsi.fastutil.longs.LongOpenHashSet;
import it.unimi.dsi.fastutil.longs.LongSet;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

import net.minecraft.core.SectionPos;

/**
 * Tracks fixed-camera occlusion convergence and compares pipeline stages by world section coordinate
 * and terrain layer mask so equal-count member swaps and partial-layer drops are always detected.
 */
final class CompletenessTracker {
    private static final int SAMPLE_LIMIT = 32;

    record StageSnapshot(LongOpenHashSet candidates, LongOpenHashSet candidatesCompiled,
                         LongOpenHashSet scheduled, LongOpenHashSet completed,
                         Long2IntOpenHashMap published, Long2IntOpenHashMap resident,
                         Long2IntOpenHashMap visible, Long2IntOpenHashMap drawn,
                         int invalidVisibleIds) {
        StageCounts counts() {
            return new StageCounts(candidates.size(), scheduled.size(), completed.size(),
                published.size(), resident.size(), visible.size(), drawn.size());
        }
    }

    record SetDiff(long[] added, long[] removed, int beforeSize, int afterSize) {
        boolean changed() {
            return added.length != 0 || removed.length != 0;
        }

        boolean memberSwap() {
            return beforeSize == afterSize && changed();
        }
    }

    record StageCounts(int candidates, int scheduled, int completed, int published,
                       int resident, int visible, int drawn) {
    }

    record StageMismatches(int candidatesUncompiled,
                           int publishedNotResident, int publishedLayersNotResident,
                           int publishedNotVisible, int publishedLayersNotVisible,
                           int visibleNotPublished, int visibleLayersNotPublished,
                           int visibleNotDrawn, int visibleLayersNotDrawn,
                           int drawnNotVisible, int drawnLayersNotVisible,
                           int invalidVisibleIds) {
        boolean hasAny() {
            return candidatesUncompiled > 0
                || publishedNotResident > 0 || publishedLayersNotResident > 0
                || publishedNotVisible > 0 || publishedLayersNotVisible > 0
                || visibleNotPublished > 0 || visibleLayersNotPublished > 0
                || visibleNotDrawn > 0 || visibleLayersNotDrawn > 0
                || drawnNotVisible > 0 || drawnLayersNotVisible > 0
                || invalidVisibleIds > 0;
        }
    }

    record Report(double convergenceWallMs, int passes, int baselineResets, boolean converged, long extraBuilds,
                  int initialMissingCandidates, int initialRemovedCandidates,
                  int initialMissingPublished, int initialRemovedPublished,
                  int totalAddedCandidates, int totalRemovedCandidates,
                  int totalAddedPublished, int totalRemovedPublished,
                  boolean memberSwapDetected, List<int[]> initialMissingSample,
                  StageCounts initialStages, StageCounts finalStages, StageMismatches finalMismatches) {
        boolean passesGate(boolean production, boolean strict) {
            if (!converged || finalMismatches.hasAny()) {
                return false;
            }
            if (production && (initialMissingPublished > 0 || initialRemovedPublished > 0
                || totalAddedPublished > 0 || totalRemovedPublished > 0)) {
                return false;
            }
            if (strict && (initialMissingCandidates > 0 || initialMissingPublished > 0
                || totalAddedCandidates > 0 || totalAddedPublished > 0 || memberSwapDetected)) {
                return false;
            }
            return true;
        }
    }

    private StageSnapshot initial;
    private StageSnapshot previous;
    private long startNs;
    private long startBuilds;
    private long previousBuilds;
    private int passes;
    private int initialMissingCandidates;
    private int initialRemovedCandidates;
    private int initialMissingPublished;
    private int initialRemovedPublished;
    private boolean memberSwapDetected;
    private List<int[]> initialMissingSample = List.of();

    void begin(StageSnapshot snapshot, long builds, long nowNs) {
        initial = snapshot;
        previous = snapshot;
        startNs = nowNs;
        startBuilds = builds;
        previousBuilds = builds;
        passes = 0;
        initialMissingCandidates = 0;
        initialRemovedCandidates = 0;
        initialMissingPublished = 0;
        initialRemovedPublished = 0;
        memberSwapDetected = false;
        initialMissingSample = List.of();
    }

    boolean recordPass(StageSnapshot current, long builds) {
        passes++;
        SetDiff candidateDiff = diff(previous.candidates, current.candidates);
        SetDiff publishedDiff = diffLayers(previous.published, current.published);
        long passBuilds = builds - previousBuilds;
        if (passes == 1) {
            initialMissingCandidates = candidateDiff.added.length;
            initialRemovedCandidates = candidateDiff.removed.length;
            initialMissingPublished = publishedDiff.added.length;
            initialRemovedPublished = publishedDiff.removed.length;
            long[] sampleSource = publishedDiff.added.length > 0 ? publishedDiff.added : candidateDiff.added;
            initialMissingSample = sampleCoords(sampleSource);
        }
        if (candidateDiff.memberSwap() || publishedDiff.memberSwap()
            || candidateDiff.removed.length > 0 || publishedDiff.removed.length > 0) {
            memberSwapDetected = true;
        }
        previous = current;
        previousBuilds = builds;
        return !candidateDiff.changed() && !publishedDiff.changed() && passBuilds == 0;
    }

    Report finish(long nowNs, long builds, boolean converged, int baselineResets) {
        SetDiff totalCandidates = diff(initial.candidates, previous.candidates);
        SetDiff totalPublished = diffLayers(initial.published, previous.published);
        if (totalCandidates.memberSwap() || totalPublished.memberSwap()) {
            memberSwapDetected = true;
        }
        StageMismatches mismatches = stageMismatches(previous);
        return new Report((nowNs - startNs) / 1e6, passes, baselineResets, converged, builds - startBuilds,
            initialMissingCandidates, initialRemovedCandidates,
            initialMissingPublished, initialRemovedPublished,
            totalCandidates.added.length, totalCandidates.removed.length,
            totalPublished.added.length, totalPublished.removed.length,
            memberSwapDetected, initialMissingSample,
            initial.counts(), previous.counts(), mismatches);
    }

    static SetDiff diff(LongSet before, LongSet after) {
        long[] added = new long[after.size()];
        int addedCount = 0;
        var afterIt = after.iterator();
        while (afterIt.hasNext()) {
            long node = afterIt.nextLong();
            if (!before.contains(node)) {
                added[addedCount++] = node;
            }
        }
        long[] removed = new long[before.size()];
        int removedCount = 0;
        var beforeIt = before.iterator();
        while (beforeIt.hasNext()) {
            long node = beforeIt.nextLong();
            if (!after.contains(node)) {
                removed[removedCount++] = node;
            }
        }
        added = Arrays.copyOf(added, addedCount);
        removed = Arrays.copyOf(removed, removedCount);
        Arrays.sort(added);
        Arrays.sort(removed);
        return new SetDiff(added, removed, before.size(), after.size());
    }

    static SetDiff diffLayers(Long2IntOpenHashMap before, Long2IntOpenHashMap after) {
        long[] added = new long[after.size()];
        int addedCount = 0;
        for (Long2IntMap.Entry entry : after.long2IntEntrySet()) {
            long node = entry.getLongKey();
            int afterMask = entry.getIntValue();
            int beforeMask = before.get(node);
            if ((afterMask & ~beforeMask) != 0) {
                added[addedCount++] = node;
            }
        }
        long[] removed = new long[before.size()];
        int removedCount = 0;
        for (Long2IntMap.Entry entry : before.long2IntEntrySet()) {
            long node = entry.getLongKey();
            int beforeMask = entry.getIntValue();
            int afterMask = after.get(node);
            if ((beforeMask & ~afterMask) != 0) {
                removed[removedCount++] = node;
            }
        }
        added = Arrays.copyOf(added, addedCount);
        removed = Arrays.copyOf(removed, removedCount);
        Arrays.sort(added);
        Arrays.sort(removed);
        return new SetDiff(added, removed, before.size(), after.size());
    }

    static StageMismatches stageMismatches(StageSnapshot snapshot) {
        int[] pubRes = missingLayerCounts(snapshot.published, snapshot.resident);
        int[] pubVis = missingLayerCounts(snapshot.published, snapshot.visible);
        int[] visPub = missingLayerCounts(snapshot.visible, snapshot.published);
        int[] visDrawn = missingLayerCounts(snapshot.visible, snapshot.drawn);
        int[] drawnVis = missingLayerCounts(snapshot.drawn, snapshot.visible);
        return new StageMismatches(
            missingCount(snapshot.candidates, snapshot.candidatesCompiled),
            pubRes[0], pubRes[1],
            pubVis[0], pubVis[1],
            visPub[0], visPub[1],
            visDrawn[0], visDrawn[1],
            drawnVis[0], drawnVis[1],
            snapshot.invalidVisibleIds);
    }

    /**
     * Computes the exact per-section drawn layer mask from the visible ID stream and actual GPU submissions.
     * A section with multiple layers is only considered fully drawn when EVERY layer present in that section
     * was actually submitted by either a managed terrain pass or verified unmanaged draws.
     */
    static Long2IntOpenHashMap computeDrawn(long[] visibleNodes, int[] visibleLayerMasks, int visibleCount,
                                            int managedMask, int renderedManagedMask, int[] unmanagedLayerDraws) {
        int[] expectedPerLayer = new int[3];
        for (int i = 0; i < visibleCount; i++) {
            int layers = visibleLayerMasks[i];
            for (int layer = 0; layer < 3; layer++) {
                if ((layers & (1 << layer)) != 0) {
                    expectedPerLayer[layer]++;
                }
            }
        }
        int completedLayers = 0;
        for (int layer = 0; layer < 3; layer++) {
            int bit = 1 << layer;
            if ((renderedManagedMask & bit) != 0) {
                completedLayers |= bit;
            } else if ((managedMask & bit) == 0) {
                if (unmanagedLayerDraws == null
                    || (layer < unmanagedLayerDraws.length && expectedPerLayer[layer] > 0 && unmanagedLayerDraws[layer] >= expectedPerLayer[layer])) {
                    completedLayers |= bit;
                }
            }
        }
        Long2IntOpenHashMap drawn = new Long2IntOpenHashMap(visibleCount);
        for (int i = 0; i < visibleCount; i++) {
            int drawnMask = visibleLayerMasks[i] & completedLayers;
            if (drawnMask != 0) {
                drawn.put(visibleNodes[i], drawnMask);
            }
        }
        return drawn;
    }

    private static int[] missingLayerCounts(Long2IntOpenHashMap expected, Long2IntOpenHashMap actual) {
        int missingSections = 0;
        int missingLayers = 0;
        for (Long2IntMap.Entry entry : expected.long2IntEntrySet()) {
            int expectedMask = entry.getIntValue();
            if (expectedMask == 0) {
                continue;
            }
            int actualMask = actual.get(entry.getLongKey());
            int missing = expectedMask & ~actualMask;
            if (missing != 0) {
                missingSections++;
                missingLayers += Integer.bitCount(missing);
            }
        }
        return new int[] {missingSections, missingLayers};
    }

    private static int missingCount(LongSet expected, LongSet actual) {
        int missing = 0;
        var it = expected.iterator();
        while (it.hasNext()) {
            if (!actual.contains(it.nextLong())) {
                missing++;
            }
        }
        return missing;
    }

    private static List<int[]> sampleCoords(long[] nodes) {
        int limit = Math.min(nodes.length, SAMPLE_LIMIT);
        List<int[]> sample = new ArrayList<>(limit);
        for (int i = 0; i < limit; i++) {
            long node = nodes[i];
            sample.add(new int[] {SectionPos.x(node), SectionPos.y(node), SectionPos.z(node)});
        }
        return sample;
    }
}
