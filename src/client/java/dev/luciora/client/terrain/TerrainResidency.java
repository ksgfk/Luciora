package dev.luciora.client.terrain;

import static java.lang.foreign.ValueLayout.JAVA_INT;

import dev.luciora.bridge.NativeFrameBuffer;
import dev.luciora.bridge.NativeRenderer;
import it.unimi.dsi.fastutil.ints.IntArrayList;
import it.unimi.dsi.fastutil.ints.IntArrays;
import it.unimi.dsi.fastutil.longs.Long2ObjectOpenHashMap;
import it.unimi.dsi.fastutil.objects.ObjectArrayList;
import java.lang.foreign.MemorySegment;
import java.nio.ByteOrder;
import java.util.Arrays;
import java.util.BitSet;
import net.minecraft.core.SectionPos;
/** Render-thread residency. Commit only after a successful native submission. */
final class TerrainResidency {
    static final long UPLOAD_BUDGET = 3L * 1024 * 1024;
    static final Runnable NOOP = () -> {};
    static {
        if (ByteOrder.nativeOrder() != ByteOrder.LITTLE_ENDIAN)
            throw new IllegalStateException("Luciora requires little-endian native byte order");
    }
    private final Long2ObjectOpenHashMap<SectionPayload> residentBySection = new Long2ObjectOpenHashMap<>(4096);
    final ObjectArrayList<SectionPayload> pendingRemovals = new ObjectArrayList<>();
    private final IntArrayList candidates = new IntArrayList(1024);
    private final ObjectArrayList<SectionPayload> staged = new ObjectArrayList<>(1024);
    private final IntArrayList freeMeshSlots = new IntArrayList(1024), freeInstanceSlots = new IntArrayList(1024);
    private final ObjectArrayList<SectionPayload> evicting = new ObjectArrayList<>();
    private record IndexUpload(SectionPayload section, MeshPayload.IndexSnapshot snapshot) {}
    private final ObjectArrayList<IndexUpload> indexUploads = new ObjectArrayList<>();
    private final ObjectArrayList<SectionPayload> dirtyIndicesScratch = new ObjectArrayList<>();
    private int[] instScratch = new int[4096 * 4];
    private int[] visScratch = new int[4096 * 6];
    private int[] drawIds;
    private final BitSet populatedInstances = new BitSet();
    private TerrainCapture.Buffer capture;
    private long epoch, frameId;
    private int residentCount, stagedMeshCount;
    private int nextMeshSlot = 1, nextInstanceSlot;
    private long visibleVersion, originsVersion, instancesVersion;
    private int lastVisCount, lastInstanceCapacity;
    private int lowUseFrames, reversibleEvictions;
    private int lastReuseFlags;
    private boolean hasDeferredUploads;
    private boolean lastFrameCommitted;
    private boolean uncommittedPrepare, pendingAllowReuse, lastDrawIds;
    long uploadBytes;

    void reset(long epoch) {
        for (var section : staged) {
            clearSlots(section);
            if (epoch == 0)
                section.releaseBuffers();
        }
        for (var section : residentBySection.values()) {
            clearSlots(section);
            if (epoch == 0)
                section.releaseBuffers();
        }
        for (var section : pendingRemovals) {
            if (section.uploadedEpoch == this.epoch)
                clearSlots(section);
            if (epoch == 0)
                section.releaseBuffers();
        }
        residentBySection.clear();
        pendingRemovals.clear();
        staged.clear();
        stagedMeshCount = 0;
        evicting.clear();
        candidates.clear();
        indexUploads.clear();
        freeMeshSlots.clear();
        freeInstanceSlots.clear();
        dirtyIndicesScratch.clear();
        capture = null;
        this.epoch = epoch;
        residentCount = 0;
        nextMeshSlot = 1;
        nextInstanceSlot = 0;
        visibleVersion = 0;
        originsVersion = 0;
        instancesVersion = 0;
        lastVisCount = 0;
        lastInstanceCapacity = 0;
        lowUseFrames = reversibleEvictions = 0;
        lastReuseFlags = 0;
        hasDeferredUploads = false;
        lastFrameCommitted = false;
        uncommittedPrepare = false;
    }
    private static void clearSlots(SectionPayload section) {
        section.instanceSlot = -1;
        for (var layer : section.layers)
            if (layer != null)
                layer.slotId = 0;
    }
    private void releaseSlots(SectionPayload section) {
        freeInstanceSlots.push(section.instanceSlot);
        section.instanceSlot = -1;
        for (var layer : section.layers)
            if (layer != null && layer.slotId != 0) {
                freeMeshSlots.push(layer.slotId);
                layer.slotId = 0;
            }
    }
    private void discardStaged() {
        for (int i = staged.size() - 1; i >= 0; --i)
            releaseSlots(staged.get(i));
        staged.clear();
        stagedMeshCount = 0;
    }
    boolean trimLowUse(int visibleSections) {
        int visibleInts = Math.multiplyExact(Math.max(1024, visibleSections), 18);
        int assigned = nextInstanceSlot - freeInstanceSlots.size();
        boolean smallInstances = nextInstanceSlot >= 4096 && assigned <= nextInstanceSlot / 2;
        boolean smallVisible = visScratch.length > 4096 * 6 && visibleInts <= visScratch.length / 4;
        if ((!smallInstances && !smallVisible) || reversibleEvictions != 0 || uncommittedPrepare) {
            lowUseFrames = 0;
            return false;
        }
        if (++lowUseFrames < 120)
            return false;
        lowUseFrames = 0;
        if (smallVisible) {
            int size = Math.max(4096 * 6, Integer.highestOneBit(visibleInts - 1) << 1);
            visScratch = Arrays.copyOf(visScratch, size);
            if (drawIds != null)
                drawIds = Arrays.copyOf(drawIds, size / 3);
        }
        if (!smallInstances) return false;
        var free = new BitSet(nextInstanceSlot);
        for (int i = 0; i < freeInstanceSlots.size(); ++i)
            free.set(freeInstanceSlots.getInt(i));
        int end = free.previousClearBit(nextInstanceSlot - 1) + 1;
        if (end == nextInstanceSlot) return false;
        int keep = 0;
        for (int i = 0; i < freeInstanceSlots.size(); ++i) {
            int slot = freeInstanceSlots.getInt(i);
            if (slot < end)
                freeInstanceSlots.set(keep++, slot);
        }
        freeInstanceSlots.size(keep);
        freeInstanceSlots.trim();
        nextInstanceSlot = end;
        instScratch = Arrays.copyOf(instScratch, Math.max(4096 * 4, Math.min(instScratch.length, Math.max(end, 1) * 6)));
        populatedInstances.clear();
        lastFrameCommitted = false;
        originsVersion = instancesVersion = 0;
        return true;
    }
    private void ensureScratchCapacity(int sectionCount, boolean needsDrawIds) {
        int neededInst = Math.multiplyExact(nextInstanceSlot, 4);
        if (instScratch.length < neededInst) {
            int cap = instScratch.length;
            while (cap < neededInst)
                cap = Math.multiplyExact(cap, 2);
            instScratch = Arrays.copyOf(instScratch, cap);
        }
        int neededVis = Math.multiplyExact(Math.max(1024, sectionCount), 18); // up to 3 layers * 6 ints
        if (visScratch.length < neededVis) {
            int cap = visScratch.length;
            while (cap < neededVis)
                cap = Math.multiplyExact(cap, 2);
            visScratch = new int[cap];
        }
        if (needsDrawIds && (drawIds == null || drawIds.length < neededVis / 3))
            drawIds = new int[visScratch.length / 3];
    }
    private static <T> void swapPop(ObjectArrayList<T> list, int index) {
        int last = list.size() - 1;
        if (index != last)
            list.set(index, list.get(last));
        list.remove(last);
    }
    private void emitIndexUploads(NativeFrameBuffer frame) {
        for (int i = 0; i < indexUploads.size(); i++) {
            var update = indexUploads.get(i);
            long slotId = Integer.toUnsignedLong(update.section.layers[2].slotId);
            frame.indexPooled(slotId, update.snapshot.pin(), update.snapshot.count, update.snapshot.stride, update.snapshot);
        }
    }
    int reuseFlags() {
        return lastReuseFlags;
    }
    int effectiveVisibleCount() {
        return lastVisCount;
    }
    void prepare(TerrainCapture.Buffer capture, NativeFrameBuffer frame) {
        prepare(capture, frame, false);
    }
    void prepare(TerrainCapture.Buffer capture, NativeFrameBuffer frame, boolean allowReuse) {
        prepare(capture, frame, allowReuse, false);
    }
    void prepare(TerrainCapture.Buffer capture, NativeFrameBuffer frame, boolean allowReuse, boolean needsDrawIds) {
        trimLowUse(capture.count);
        boolean idsChanged = needsDrawIds != lastDrawIds;
        lastDrawIds = needsDrawIds;
        if (!needsDrawIds)
            drawIds = null;
        if (uncommittedPrepare) {
            lastFrameCommitted = false;
        }
        discardStaged();
        uncommittedPrepare = true;
        pendingAllowReuse = allowReuse;
        this.capture = capture;
        frameId = NativeRenderer.nextFrameId();
        candidates.clear();
        evicting.clear();
        indexUploads.clear();
        uploadBytes = 0;
        lastReuseFlags = 0;

        long baseVersion = allowReuse && lastFrameCommitted ? instancesVersion : 0;
        if (baseVersion == 0)
            populatedInstances.clear();
        boolean canReuse = !idsChanged && allowReuse && capture.fastReused && lastFrameCommitted && !hasDeferredUploads && pendingRemovals.isEmpty();
        if (canReuse) {
            dirtyIndicesScratch.clear();
            TerrainCapture.drainDirtyIndices(dirtyIndicesScratch);
            for (int i = 0; i < dirtyIndicesScratch.size(); i++) {
                var payload = dirtyIndicesScratch.get(i);
                if (payload.uploadedEpoch != epoch && capture.contains(payload)) {
                    canReuse = false;
                    break;
                }
            }
        }
        if (canReuse) {
            for (int i = 0; i < dirtyIndicesScratch.size(); i++) {
                var p = dirtyIndicesScratch.get(i);
                if (p.uploadedEpoch != epoch || p.layers[2] == null)
                    continue;
                var idx = p.layers[2].indices;
                if (capture.contains(p))
                    capture.indices[p.capturedSlot] = idx;
                if (idx != null && idx != p.uploadedIndices && idx.canPin() && p.dirtyIndexFrame != frameId) {
                    p.dirtyIndexFrame = frameId;
                    indexUploads.add(new IndexUpload(p, idx));
                    uploadBytes += idx.byteSize();
                }
            }
            dirtyIndicesScratch.clear();
            frame.begin(0, 0, 0, indexUploads.size(), 0);
            frame.instancePool(nextInstanceSlot, baseVersion, 0);
            if (needsDrawIds)
                frame.setVisibleDrawIds(drawIds);
            emitIndexUploads(frame);
            lastReuseFlags = NativeRenderer.REUSE_VISIBLE | NativeRenderer.REUSE_INSTANCES;
            frame.versions(visibleVersion, originsVersion, instancesVersion);
            return;
        }

        dirtyIndicesScratch.clear();
        if (capture.fastReused)
            TerrainCapture.clearDirtyIndices();
        final int count = capture.count;
        final var payloads = capture.payloads;
        final var indicesArr = capture.indices;
        final var originX = capture.originX;
        final var originY = capture.originY;
        final var originZ = capture.originZ;
        final var fadeStart = capture.fadeStart;
        final var elementMask = capture.elementMask;
        final var distKey = capture.distKey;
        long total = 0;
        // A renderer epoch change or a second preparation of the same snapshot needs a fresh scan.
        boolean checkedAtCapture = capture.checkedResidencyEpoch == epoch && epoch != 0 &&
                                   (!capture.partialRefresh || (lastFrameCommitted && !hasDeferredUploads));
        capture.checkedResidencyEpoch = 0;
        boolean refreshIndices = capture.fastReused || (capture.partialRefresh && !checkedAtCapture);
        int updateCount = checkedAtCapture ? capture.uploadCandidates.size() : count;
        for (int entry = 0; entry < updateCount; entry++) {
            int i = checkedAtCapture ? capture.uploadCandidates.getInt(entry) : entry;
            var p = payloads[i];
            var indices = indicesArr[i];
            if (refreshIndices || (indices != null && indices != p.uploadedIndices && !indices.canPin())) {
                var tr = p.layers[2];
                indices = tr == null ? null : tr.indices;
                indicesArr[i] = indices;
            }
            if (p.uploadedEpoch == epoch) {
                if (indices != null && indices != p.uploadedIndices && indices.canPin()) {
                    indexUploads.add(new IndexUpload(p, indices));
                    uploadBytes += indices.byteSize();
                }
            } else if (p.epoch == capture.epoch && p.hasVertices() && (p.layers[2] == null || (indices != null && indices.canPin()))) {
                candidates.add(i);
                total += p.uploadBytes(indices);
            }
        }
        if (total + uploadBytes > UPLOAD_BUDGET) {
            if (!capture.hasExplicitDistKeys) {
                final double camX = capture.camX, camY = capture.camY, camZ = capture.camZ;
                for (int i = 0; i < candidates.size(); i++) {
                    int slot = candidates.getInt(i);
                    double dx = originX[slot] - camX, dy = originY[slot] - camY, dz = originZ[slot] - camZ;
                    distKey[slot] = TerrainCapture.distanceKey(dx * dx + dy * dy + dz * dz);
                }
            }
            IntArrays.unstableSort(candidates.elements(), 0, candidates.size(),
                                   (a, b) -> Integer.compare(distKey[a], distKey[b]));
        }
        long dataBytes = 0;
        for (int i = 0; i < candidates.size(); i++) {
            int entry = candidates.getInt(i);
            var p = payloads[entry];
            var indices = indicesArr[entry];
            long bytes = p.uploadBytes(indices);
            if (uploadBytes + bytes > UPLOAD_BUDGET && (!staged.isEmpty() || uploadBytes != 0))
                break;
            staged.add(p);
            p.stagedFrame = frameId;
            p.instanceSlot = freeInstanceSlots.isEmpty() ? nextInstanceSlot++ : freeInstanceSlots.popInt();
            populatedInstances.clear(p.instanceSlot);
            p.sectionKey = SectionPos.asLong(originX[entry] >> 4, originY[entry] >> 4, originZ[entry] >> 4);
            uploadBytes += bytes;
            if (indices != null)
                indexUploads.add(new IndexUpload(p, indices));
            for (var layer : p.layers)
                if (layer != null) {
                    layer.slotId = freeMeshSlots.isEmpty() ? nextMeshSlot++ : freeMeshSlots.popInt();
                    stagedMeshCount++;
                    var layout = layer.uploadLayout();
                    if (layout != null && layout.originalQuadGroups != null) {
                        dataBytes += NativeFrameBuffer.alignedBytes(layout.originalQuadGroups.length);
                    }
                }
        }
        hasDeferredUploads = staged.size() < candidates.size();
        frame.begin(count * 3, count, pendingRemovals.size() * 3, stagedMeshCount, indexUploads.size(), dataBytes);
        frame.instancePool(nextInstanceSlot, baseVersion, count);
        emitIndexUploads(frame);
        for (int i = 0; i < staged.size(); i++) {
            for (var layer : staged.get(i).layers)
                if (layer != null) {
                    var layout = layer.uploadLayout();
                    frame.meshPooled(Integer.toUnsignedLong(layer.slotId), layer.pin(), layer.vertexCount, layer.mode,
                                     layout.groupQuadCounts, layer.layoutFlags, layout.minBounds, layout.maxBounds, layout.originalQuadGroups, layer);
                }
        }
        int[] previousVisible = visScratch;
        ensureScratchCapacity(count, needsDrawIds);
        boolean originsChanged = originsVersion == 0;
        boolean instancesChanged = instancesVersion == 0;
        boolean visibleChanged = idsChanged || previousVisible != visScratch || visibleVersion == 0 || !staged.isEmpty();
        final int[] instArr = instScratch;
        final int[] visArr = visScratch;
        int visCount = 0;
        int visOff = 0;
        int nextSectionInfo = 0;
        for (int i = 0; i < count; i++) {
            var p = payloads[i];
            int mask = elementMask[i];
            // Minecraft emits one instance per drawable section layer before native upload budgeting.
            boolean shadow = i >= capture.shadowStart;
            int groups = shadow ? 0 : -1;
            int solidInfo = nextSectionInfo;
            int cutoutInfo = solidInfo + ((mask & 127) == 0 ? 0 : 1);
            int translucentInfo = cutoutInfo + ((mask & 0x7f00) == 0 ? 0 : 1);
            nextSectionInfo = translucentInfo + ((mask & 0x7f0000) == 0 ? 0 : 1);
            if (p.uploadedEpoch != epoch && p.stagedFrame != frameId) {
                long key = SectionPos.asLong(originX[i] >> 4, originY[i] >> 4, originZ[i] >> 4);
                p = residentBySection.get(key);
                if (p == null || p.uploadedEpoch != epoch)
                    continue;
                mask = 0;
                var layers = p.layers;
                if (layers[0] != null)
                    mask |= 1;
                if (layers[1] != null)
                    mask |= 1 << 8;
                if (layers[2] != null)
                    mask |= 1 << 16;
            }
            p.lastActiveFrame = frameId;
            if (mask == 0)
                continue;
            var layers = p.layers;
            int instance = p.instanceSlot;
            int instOff = instance * 4;
            int ox = originX[i], oy = originY[i], oz = originZ[i];
            int startMs = fadeStart[i];
            boolean originDiff = instArr[instOff] != ox || instArr[instOff + 1] != oy || instArr[instOff + 2] != oz;
            originsChanged |= originDiff;
            boolean instanceDiff = originDiff || instArr[instOff + 3] != startMs;
            instancesChanged |= instanceDiff;
            if (instanceDiff || !populatedInstances.get(instance)) {
                frame.updateInstance(instance, ox, oy, oz, startMs);
                populatedInstances.set(instance);
            }
            instArr[instOff] = ox;
            instArr[instOff + 1] = oy;
            instArr[instOff + 2] = oz;
            instArr[instOff + 3] = startMs;
            var l0 = layers[0];
            if (l0 != null && (mask & 127) != 0) {
                int slotId = l0.slotId;
                visibleChanged |= visArr[visOff] != slotId || visArr[visOff + 1] != 0 || visArr[visOff + 2] != groups ||
                                  visArr[visOff + 3] != 0 || visArr[visOff + 4] != instance || visArr[visOff + 5] != 1;
                visArr[visOff] = slotId;
                visArr[visOff + 1] = 0;
                visArr[visOff + 2] = groups;
                visArr[visOff + 3] = 0;
                visArr[visOff + 4] = instance;
                visArr[visOff + 5] = 1;
                if (needsDrawIds)
                    visibleChanged |= setDrawIds(visCount, shadow ? -1 : solidInfo);
                visOff += 6;
                visCount++;
            }
            var l1 = layers[1];
            if (l1 != null && ((mask >>> 8) & 127) != 0) {
                int slotId = l1.slotId;
                visibleChanged |= visArr[visOff] != slotId || visArr[visOff + 1] != 0 || visArr[visOff + 2] != groups ||
                                  visArr[visOff + 3] != 0 || visArr[visOff + 4] != instance || visArr[visOff + 5] != 1;
                visArr[visOff] = slotId;
                visArr[visOff + 1] = 0;
                visArr[visOff + 2] = groups;
                visArr[visOff + 3] = 0;
                visArr[visOff + 4] = instance;
                visArr[visOff + 5] = 1;
                if (needsDrawIds)
                    visibleChanged |= setDrawIds(visCount, shadow ? -1 : cutoutInfo);
                visOff += 6;
                visCount++;
            }
            var l2 = layers[2];
            if (l2 != null && ((mask >>> 16) & 127) != 0) {
                int slotId = l2.slotId;
                int sortKey = count - i;
                visibleChanged |= visArr[visOff] != slotId || visArr[visOff + 1] != 0 || visArr[visOff + 2] != groups ||
                                  visArr[visOff + 3] != sortKey || visArr[visOff + 4] != instance || visArr[visOff + 5] != 1;
                visArr[visOff] = slotId;
                visArr[visOff + 1] = 0;
                visArr[visOff + 2] = groups;
                visArr[visOff + 3] = sortKey;
                visArr[visOff + 4] = instance;
                visArr[visOff + 5] = 1;
                if (needsDrawIds)
                    visibleChanged |= setDrawIds(visCount, shadow ? -1 : translucentInfo);
                visOff += 6;
                visCount++;
            }
        }
        for (int i = pendingRemovals.size() - 1; i >= 0; i--) {
            var p = pendingRemovals.get(i);
            if (p.uploadedEpoch != epoch) {
                if (p.stagedFrame != frameId) {
                    p.releaseBuffers();
                    swapPop(pendingRemovals, i);
                }
                continue;
            }
            if (p.lastActiveFrame == frameId)
                continue;
            evicting.add(p);
            for (var layer : p.layers)
                if (layer != null) {
                    frame.removeMesh(Integer.toUnsignedLong(layer.slotId));
                }
        }
        if (visCount > 0)
            MemorySegment.copy(visArr, 0, frame.visibleSegment(), JAVA_INT, 0, visOff);
        frame.setVisibleCount(visCount);
        if (needsDrawIds)
            frame.setVisibleDrawIds(drawIds);
        if (visibleChanged || lastVisCount != visCount || !evicting.isEmpty())
            visibleVersion = frameId;
        if (originsChanged || lastInstanceCapacity != nextInstanceSlot)
            originsVersion = frameId;
        if (instancesChanged || lastInstanceCapacity != nextInstanceSlot)
            instancesVersion = frameId;
        frame.versions(visibleVersion, originsVersion, instancesVersion);
        lastVisCount = visCount;
        lastInstanceCapacity = nextInstanceSlot;
    }
    private boolean setDrawIds(int item, int sectionInfo) {
        int at = 2 * item;
        boolean changed = drawIds[at + 1] != sectionInfo;
        // Packed terrain addresses live in BufferStartOffsets. Minecraft issues every draw with base vertex zero.
        drawIds[at] = 0;
        drawIds[at + 1] = sectionInfo;
        return changed;
    }
    record ViewTransition(Runnable submitted, Runnable rollback) {}
    void commit() {
        stageCommit().submitted().run();
    }
    ViewTransition stageCommit() {
        var preparedCapture = capture;
        long preparedEpoch = epoch;
        uncommittedPrepare = false;
        lastFrameCommitted = pendingAllowReuse;
        if (staged.isEmpty() && indexUploads.isEmpty() && evicting.isEmpty())
            return new ViewTransition(NOOP, () -> {
                if (epoch == preparedEpoch) {
                    discardStaged();
                    invalidatePrepared(preparedCapture);
                }
            });
        var added = staged.toArray(SectionPayload[]::new);
        var sorts = indexUploads.toArray(IndexUpload[]::new);
        var removed = evicting.toArray(SectionPayload[]::new);
        var previousResidents = new SectionPayload[added.length + removed.length];
        var previousEpochs = new long[added.length];
        var previousSorts = new MeshPayload.IndexSnapshot[sorts.length + removed.length];
        int[] releasedSlots = new int[removed.length * 4];
        for (int i = 0; i < added.length; ++i) {
            var p = added[i];
            previousEpochs[i] = p.uploadedEpoch;
            previousResidents[i] = residentBySection.put(p.sectionKey, p);
            p.uploadedEpoch = epoch;
            ++residentCount;
        }
        staged.clear();
        stagedMeshCount = 0;
        for (int i = 0; i < sorts.length; ++i) {
            var update = sorts[i];
            previousSorts[i] = update.section.uploadedIndices;
            update.section.uploadedIndices = update.snapshot;
        }
        indexUploads.clear();
        for (int i = 0; i < removed.length; ++i) {
            var p = removed[i];
            previousSorts[sorts.length + i] = p.uploadedIndices;
            previousResidents[added.length + i] = residentBySection.get(p.sectionKey);
            releasedSlots[4 * i] = p.instanceSlot;
            for (int layer = 0; layer < 3; ++layer)
                if (p.layers[layer] != null)
                    releasedSlots[4 * i + layer + 1] = p.layers[layer].slotId;
            p.uploadedEpoch = 0;
            p.uploadedIndices = null;
            releaseSlots(p);
            if (residentBySection.get(p.sectionKey) == p)
                residentBySection.remove(p.sectionKey);
            --residentCount;
        }
        if (removed.length > 0) {
            for (int i = pendingRemovals.size() - 1; i >= 0; --i)
                if (pendingRemovals.get(i).uploadedEpoch != epoch)
                    swapPop(pendingRemovals, i);
        }
        evicting.clear();
        if (removed.length != 0) ++reversibleEvictions;
        Runnable rollback = () -> {
            if (epoch != preparedEpoch)
                return;
            if (removed.length != 0) --reversibleEvictions;
            discardStaged();
            for (int i = removed.length - 1; i >= 0; --i) {
                var p = removed[i];
                p.uploadedEpoch = preparedEpoch;
                p.uploadedIndices = previousSorts[sorts.length + i];
                int instance = releasedSlots[4 * i];
                if (!freeInstanceSlots.rem(instance))
                    throw new IllegalStateException("Evicted terrain instance slot is no longer free");
                p.instanceSlot = instance;
                for (int layer = 2; layer >= 0; --layer) {
                    int slot = releasedSlots[4 * i + layer + 1];
                    if (slot == 0)
                        continue;
                    if (!freeMeshSlots.rem(slot))
                        throw new IllegalStateException("Evicted terrain mesh slot is no longer free");
                    p.layers[layer].slotId = slot;
                }
                var previous = previousResidents[added.length + i];
                if (previous != null)
                    residentBySection.put(p.sectionKey, previous);
                ++residentCount;
                if (!pendingRemovals.contains(p))
                    pendingRemovals.add(p);
            }
            for (int i = sorts.length - 1; i >= 0; --i) {
                var p = sorts[i].section;
                p.uploadedIndices = previousSorts[i];
                TerrainCapture.recordDirtyIndices(p);
            }
            for (int i = added.length - 1; i >= 0; --i) {
                var p = added[i];
                releaseSlots(p);
                p.uploadedEpoch = previousEpochs[i];
                if (previousResidents[i] == null)
                    residentBySection.remove(p.sectionKey);
                else
                    residentBySection.put(p.sectionKey, previousResidents[i]);
                --residentCount;
            }
            invalidatePrepared(preparedCapture);
        };
        return new ViewTransition(() -> {
            if (removed.length != 0 && epoch == preparedEpoch) --reversibleEvictions;
            for (var section : added)
                for (var layer : section.layers)
                    if (layer != null)
                        layer.releaseVertices();
            for (var update : sorts)
                update.snapshot.releaseBuffer();
            for (var section : removed)
                section.releaseBuffers();
        }, rollback);
    }
    private void invalidatePrepared(TerrainCapture.Buffer preparedCapture) {
        lastFrameCommitted = false;
        if (preparedCapture != null)
            preparedCapture.checkedResidencyEpoch = 0;
    }
    int residentCount() {
        return residentCount;
    }
}
