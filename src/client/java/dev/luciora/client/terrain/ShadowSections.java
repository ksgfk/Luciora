package dev.luciora.client.terrain;

import it.unimi.dsi.fastutil.objects.ObjectArrayList;
import it.unimi.dsi.fastutil.objects.ReferenceOpenHashSet;
import java.util.Arrays;
import java.util.BitSet;
import net.minecraft.client.SectionUpdateTracker;
import net.minecraft.client.multiplayer.ClientLevel;
import net.minecraft.client.renderer.ViewArea;
import net.minecraft.client.renderer.chunk.RenderRegionCache;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher;
import net.minecraft.client.renderer.culling.Frustum;
import net.minecraft.client.renderer.state.level.LevelRenderState;
import net.minecraft.client.renderer.state.level.SectionUpdateRenderState;
import net.minecraft.core.SectionPos;
import net.minecraft.world.level.chunk.status.ChunkStatus;
import net.minecraft.world.phys.AABB;
import net.minecraft.world.phys.Vec3;

/** Camera-independent caster coverage. Main-view extraction always gets first use of the rebuild budget. */
public final class ShadowSections {
    // The depth axis rotates with the key light. Before extraction its
    // union with the outer cascade fits a sphere, not a 14-section cube.
    private static final int CASTER_RADIUS = 192;
    private static final int HALF_DEPTH = 256;
    private static final int REACH = (int)Math.ceil(Math.hypot(CASTER_RADIUS, HALF_DEPTH));
    private static final int RANGE = REACH / 16 + 1;
    private static final int BLOCK_ENTITY_RADIUS = 96;
    private static final int REBUILDS = 12;
    private static volatile ShadowSections current;
    private final ViewArea area;
    private final SectionIndex index;
    private final BitSet resident = new BitSet();
    private boolean bound;
    private final int[] offsets;
    private long visibleVersion = Long.MIN_VALUE;
    private final SectionPos center;
    final SectionRenderDispatcher.RenderSection[] candidates;
    private final ObjectArrayList<SectionRenderDispatcher.RenderSection> blockEntities = new ObjectArrayList<>();
    private final ReferenceOpenHashSet<SectionRenderDispatcher.RenderSection> seen = new ReferenceOpenHashSet<>();
    private CasterFrustum actors;
    private int cursor;
    private boolean extracting;

    // The extra frustum applies only to the game extraction of entities. The
    // unmodified main frustum still selects terrain, clouds, particles and lights.
    private static final class CasterFrustum extends Frustum {
        private Vec3 camera;

        CasterFrustum(Frustum view) {
            super(view);
        }

        @Override
        public boolean isVisible(AABB box) {
            return super.isVisible(box) || box.distanceToSqr(camera) <= CASTER_RADIUS * CASTER_RADIUS;
        }
    }

    // A section's index is stable across rotations of this view area. Updates can
    // arrive from a mesh publication while extraction is reading the membership.
    static final class CasterIndex {
        private final int[] rank;
        private final BitSet occupied = new BitSet();
        private volatile boolean changed;

        CasterIndex(int size) {
            rank = new int[size];
        }

        void reset() {
            Arrays.fill(rank, 0);
            occupied.clear();
            changed = true;
        }

        void bind(int slot, int order, boolean present) {
            rank[slot] = order + 1;
            if (present) occupied.set(order);
        }

        void publish(int slot, boolean present) {
            int order = rank[slot] - 1;
            if (order >= 0 && present != occupied.get(order)) {
                occupied.set(order, present);
                changed = true;
            }
        }

        boolean changed() {
            return changed;
        }

        int snapshot(BitSet result) {
            result.clear();
            result.or(occupied);
            changed = false;
            return result.cardinality();
        }
    }

    private static final class SectionIndex {
        private final CasterIndex terrain;
        private final BitSet members = new BitSet();
        private boolean initialized;
        private boolean changed;

        SectionIndex(int size) {
            terrain = new CasterIndex(size);
        }

        synchronized void update(SectionRenderDispatcher.RenderSection section) {
            terrain.publish(section.index, ((SectionStateAccess)(Object)section).luciora$state() != null);
            boolean present = !section.getSectionMesh().getRenderableBlockEntities().isEmpty();
            if (present != members.get(section.index)) {
                members.set(section.index, present);
                changed = true;
            }
        }
    }

    static void meshChanged(SectionRenderDispatcher.RenderSection section) {
        var ring = current;
        if (ring != null && ring.area.getSections().getValue(section.getSectionNode()) == section)
            ring.index.update(section);
    }

    // The camera may be anywhere inside the central section. Extend
    // the candidate box by one block for models and half for deformation.
    static boolean inShadowRange(int x, int y, int z) {
        int dx = Math.max(0, Math.abs(x) - 1) * 16;
        int dy = Math.max(0, Math.abs(y) - 1) * 16;
        int dz = Math.max(0, Math.abs(z) - 1) * 16;
        int radius = REACH + 3;
        return dx * dx + dy * dy + dz * dz <= radius * radius;
    }

    // Sort once by spherical shell and then by 4x4x4 neighbourhood.
    // Six bits per coordinate cover the complete light-space interval.
    static int[] orderedOffsets(int radius) {
        int edge = 2 * radius + 1;
        long[] keys = new long[edge * edge * edge];
        int count = 0;
        for (int z = -radius; z <= radius; z++) {
            for (int y = -radius; y <= radius; y++) {
                for (int x = -radius; x <= radius; x++) {
                    int shell = (int)Math.ceil(Math.sqrt(x * x + y * y + z * z));
                    int a = x + radius, b = y + radius, c = z + radius;
                    int group = (a >> 2) | (b >> 2) << 4 | (c >> 2) << 8;
                    keys[count++] = a | b << 6 | c << 12 | group << 18 | (long)shell << 30;
                }
            }
        }
        Arrays.sort(keys, 0, count);
        int[] offsets = new int[count];
        for (int i = 0; i < count; i++) offsets[i] = (int)keys[i] & 0x3ffff;
        return offsets;
    }

    static int[] reachableOffsets() {
        int[] order = orderedOffsets(RANGE);
        int count = 0;
        for (int offset : order) {
            int x = (offset & 63) - RANGE;
            int y = ((offset >> 6) & 63) - RANGE;
            int z = (offset >> 12) - RANGE;
            if (inShadowRange(x, y, z)) order[count++] = offset;
        }
        return Arrays.copyOf(order, count);
    }

    private ShadowSections(ViewArea area, SectionPos center, ShadowSections previous) {
        this.area = area;
        this.center = center;
        offsets = previous == null ? reachableOffsets() : previous.offsets;
        index = previous != null && previous.area == area ? previous.index : new SectionIndex(area.getSections().size());
        var storage = area.getSections();
        int edge = 2 * Math.min(storage.radius(), RANGE) + 1;
        int min = Math.max(storage.minY(), center.y() - RANGE);
        int max = Math.min(storage.maxY(), center.y() + RANGE);
        int capacity = Math.min(offsets.length, edge * edge * Math.max(0, max - min + 1));
        var sections = new SectionRenderDispatcher.RenderSection[capacity];
        int count = 0;
        for (int offset : offsets) {
            int y = center.y() + ((offset >> 6) & 63) - RANGE;
            if (y < min || y > max) continue;
            int x = (offset & 63) - RANGE;
            int z = (offset >> 12) - RANGE;
            if (Math.abs(x) > storage.radius() || Math.abs(z) > storage.radius()) continue;
            var section = storage.getValue(center.x() + x, y, center.z() + z);
            if (section != null) sections[count++] = section;
        }
        candidates = count == capacity ? sections : Arrays.copyOf(sections, count);
    }

    private static int distance(long node, SectionPos center) {
        int x = SectionPos.x(node) - center.x(), y = SectionPos.y(node) - center.y(), z = SectionPos.z(node) - center.z();
        return x * x + y * y + z * z;
    }

    boolean terrainChanged() {
        return !bound || index.terrain.changed();
    }

    // The dispatcher owns payloads. Snapshot one bit per populated
    // candidate while holding its lock, then iterate without touching
    // the other slots. Publications after the copy invalidate warm reuse.
    int snapshotTerrain() {
        synchronized (index) {
            if (!bound) {
                index.terrain.reset();
                for (int i = 0; i < candidates.length; i++) {
                    var section = candidates[i];
                    index.terrain.bind(section.index, i, ((SectionStateAccess)(Object)section).luciora$state() != null);
                }
                bound = true;
            }
            return index.terrain.snapshot(resident);
        }
    }

    int nextResident(int first) {
        return resident.nextSetBit(first);
    }

    public static void clear() {
        current = null;
    }

    static ShadowSections current() {
        return current;
    }

    public static boolean extractingActors() {
        var ring = current;
        return ring != null && ring.extracting;
    }

    private static ShadowSections acquire(ViewArea area) {
        var center = area.getCameraSectionPos();
        var ring = current;
        if (ring == null || ring.area != area || !center.equals(ring.center))
            current = ring = new ShadowSections(area, center, ring);
        return ring;
    }

    public static Frustum beginActors(ViewArea area, Frustum view) {
        if (area == null || area.getCameraSectionPos() == null) {
            clear();
            return view;
        }
        var ring = acquire(area);
        if (ring.actors == null) ring.actors = new CasterFrustum(view);
        else ring.actors.set(view);
        ring.actors.camera = new Vec3(view.getCamX(), view.getCamY(), view.getCamZ());
        ring.extracting = true;
        return ring.actors;
    }

    public static ObjectArrayList<SectionRenderDispatcher.RenderSection> withBlockEntities(
            ObjectArrayList<SectionRenderDispatcher.RenderSection> visible) {
        var ring = current;
        if (ring == null || !ring.extracting) return visible;
        synchronized (ring.index) {
            if (!ring.index.initialized) {
                for (var section : ring.area.getSections())
                    ring.index.update(section);
                ring.index.initialized = true;
            }
            long version = TerrainCapture.visibleVersion();
            if (ring.visibleVersion != version || ring.index.changed) {
                ring.filterBlockEntities(visible);
                ring.visibleVersion = version;
                ring.index.changed = false;
            }
            return ring.blockEntities;
        }
    }

    private void filterBlockEntities(ObjectArrayList<SectionRenderDispatcher.RenderSection> visible) {
        blockEntities.clear();
        seen.clear();
        // Keep vanilla order, then append only casters outside the main view.
        for (var section : visible) {
            if (!index.members.get(section.index)) continue;
            seen.add(section);
            blockEntities.add(section);
        }
        int sections = BLOCK_ENTITY_RADIUS / 16 + 1;
        for (var section : candidates) {
            if (distance(section.getSectionNode(), center) > sections * sections) break;
            if (index.members.get(section.index) && seen.add(section))
                blockEntities.add(section);
        }
    }

    public static void extract(ClientLevel level, ViewArea area, SectionUpdateTracker tracker, LevelRenderState frame, RenderRegionCache cache) {
        if (area == null || tracker == null || area.getCameraSectionPos() == null) {
            clear();
            return;
        }
        var ring = acquire(area);
        ring.extracting = false;
        ring.enqueue(level, tracker, frame, cache);
    }

    private void enqueue(ClientLevel level, SectionUpdateTracker tracker, LevelRenderState frame, RenderRegionCache cache) {
        int remaining = Math.min(REBUILDS, SectionRebuildBudget.ORDINARY_LIMIT - frame.sectionUpdateRenderStates.size());
        if (remaining <= 0) return;
        int budget = Math.min(candidates.length, 512);
        for (int i = 0; i < budget; i++) {
            var section = candidates[cursor++];
            if (cursor == candidates.length) cursor = 0;
            long node = section.getSectionNode();
            var state = tracker.getDirtyState(node);
            if (state == null || !state.isDirty()) continue;
            var chunk = level.getChunkSource().getChunk(SectionPos.x(node), SectionPos.z(node), ChunkStatus.FULL, false);
            if (chunk == null || !tracker.hasAllNeighbors(level, node)) continue;
            int index = level.getSectionIndexFromSectionY(SectionPos.y(node));
            if (index < 0 || index >= chunk.getSections().length) continue;
            if (chunk.getSection(index).hasOnlyAir() && ((SectionStateAccess)(Object)section).luciora$state() == null)
                continue;
            if (cache == null) cache = new RenderRegionCache();
            // Preserve the same region ownership, cancellation and dirty transitions as LevelExtractor.
            frame.sectionUpdateRenderStates.add(new SectionUpdateRenderState(node, state.isDirtyFromPlayer(), cache.createRegion(level, node)));
            state.setNotDirty();
            if (--remaining == 0) break;
        }
    }
}
