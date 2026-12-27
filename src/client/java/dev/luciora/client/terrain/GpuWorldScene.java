package dev.luciora.client.terrain;

import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import dev.luciora.bridge.Capabilities;
import dev.luciora.bridge.SceneFrameWriter;
import dev.luciora.client.SceneResources;
import dev.luciora.client.WorldScene;
import dev.luciora.client.material.PbrAtlases;
import dev.luciora.client.mixin.terrain.RenderSectionAccessor;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.rhi.NativeEnvironment;
import dev.luciora.client.world.Pipelines;
import dev.luciora.diagnostics.ExtractionProfile;
import dev.luciora.diagnostics.LucioraDiagnostics;
import dev.luciora.diagnostics.LucioraTelemetry;
import dev.luciora.diagnostics.SceneTelemetry;
import it.unimi.dsi.fastutil.ints.Int2ObjectOpenHashMap;
import it.unimi.dsi.fastutil.ints.IntOpenHashSet;
import it.unimi.dsi.fastutil.objects.ObjectArrayList;

import java.lang.foreign.MemorySegment;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.TreeMap;
import java.util.concurrent.ConcurrentLinkedQueue;

import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.chunk.CompiledSectionMesh;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher.RenderSection;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher.RenderSectionBufferSlice;

/**
 * Workers own staging bytes until publication. Only the render thread mutates page ranges.
 */
public final class GpuWorldScene {
    private static volatile GpuWorldScene current;
    private final TerrainStaging staging = new TerrainStaging();
    private final ConcurrentLinkedQueue<Upload> waiting = new ConcurrentLinkedQueue<>();
    private final ConcurrentLinkedQueue<SectionGeometry> retired = new ConcurrentLinkedQueue<>();
    private final IdentityHashMap<SectionGeometry, Entry> loaded = new IdentityHashMap<>();
    private final ArrayList<Page> pages = new ArrayList<>();
    private final ArrayList<Entry> updates = new ArrayList<>();
    private int[] visibleIds = new int[256];
    private int visibleIdsUsed;
    private long visibleFaces;
    private long epoch;
    private final ObjectArrayList<RenderSection> draws = new ObjectArrayList<>();
    private final boolean lockedOit;
    private int sourceSize = -1;
    private boolean singleTranslucent;
    private volatile boolean closed;

    private GpuWorldScene(boolean lockedOit) {
        this.lockedOit = lockedOit;
    }

    private record Upload(SectionRenderDispatcher dispatcher, RenderSection section, CompiledSectionMesh mesh,
                          ChunkSectionLayer layer, long sectionNode, long slotGeneration, long compileGeneration,
                          int originX, int originY, int originZ, boolean resort,
                          TerrainStaging.Slice data, Runnable notifyReady) {
    }

    static final class Entry {
        final RenderSection section;
        final SectionGeometry geometry;
        final long sectionNode;
        final long slotGeneration;
        final int originX;
        final int originY;
        final int originZ;
        final Allocation[] allocations = new Allocation[4];
        int id;
        boolean queued;

        Entry(RenderSection section, SectionGeometry geometry, long sectionNode, long slotGeneration,
              int originX, int originY, int originZ) {
            this.section = section;
            this.geometry = geometry;
            this.sectionNode = sectionNode;
            this.slotGeneration = slotGeneration;
            this.originX = originX;
            this.originY = originY;
            this.originZ = originZ;
        }

        boolean markVisible(ChunkSectionLayer layer) {
            var resident = geometry.resident(layer);
            if (resident == null || layer == ChunkSectionLayer.TRANSLUCENT && resident.indexId() == 0) {
                return false;
            }
            allocations[layer.ordinal()].page.visible = true;
            if (resident.indexId() != 0) {
                allocations[3].page.visible = true;
            }
            return true;
        }
    }

    private record Allocation(Page page, int offset, int size) {
        void release() {
            page.usedBytes -= size;
            var free = page.free;
            int start = offset;
            int length = size;
            var left = free.lowerEntry(offset);
            if (left != null && left.getKey() + left.getValue() == offset) {
                start = left.getKey();
                length += free.remove(start);
            }
            var right = free.remove(start + length);
            free.put(start, length + (right == null ? 0 : right));
        }
    }

    private static final class Page {
        final TreeMap<Integer, Integer> free = new TreeMap<>();
        final GpuBuffer buffer;
        final int stream;
        int usedBytes;
        boolean visible;

        Page(int minimum, int stream) {
            this.stream = stream;
            boolean index = stream == 3;
            int capacity = Math.max(minimum, stream == 2 ? 64 << 20 : 16 << 20);
            int usage = index ? GpuBuffer.USAGE_INDEX : GpuBuffer.USAGE_UNIFORM_TEXEL_BUFFER;
            buffer = RenderSystem.getDevice().createBuffer(() -> "Luciora.WorldPage", usage | GpuBuffer.USAGE_COPY_DST, capacity);
            free.put(0, capacity);
        }

        Allocation allocate(int size) {
            for (var range : free.entrySet()) {
                int offset = range.getKey();
                int available = range.getValue();
                if (available >= size) {
                    free.remove(offset);
                    if (available > size) {
                        free.put(offset + size, available - size);
                    }
                    usedBytes += size;
                    return new Allocation(this, offset, size);
                }
            }
            return null;
        }
    }

    public static GpuWorldScene current() {
        return current;
    }

    /**
     * Invoked exclusively at setLevel or before vanilla allChanged on successful resource reload.
     */
    public static void epoch(boolean entering) {
        var old = current;
        current = null;
        if (old != null) {
            old.close();
        }
        if (!entering || !WorldScene.MANAGED || !(RenderSystem.tryGetDevice() instanceof LucioraGpuDevice device)) {
            return;
        }
        TerrainGate.verifyEpoch();
        if (TerrainGate.allowElision() && Pipelines.cleanTerrain()) {
            // Ensure C_EXTENDED_TERRAIN_VERTEX_COLORS is observed on the main thread before workers pack geometry.
            ChunkSectionLayer.SOLID.pipeline(true, false, false, false, null, false);
            var profile = ExtractionProfile.current();
            int required = profile.requiredCapabilities();
            int available = (profile.materials() ? Capabilities.EXACT_PRIMITIVE_MATERIAL : 0) | (profile.pureVoxelAo() ? Capabilities.PURE_VOXEL_AO : 0) | Capabilities.RESIDENT_360_SCENE | (Pipelines.terrainVertex() ? Capabilities.VERTEX_POSITION_KNOWN : 0) | (Pipelines.terrainShader() ? Capabilities.SHADER_REPLACEABLE : 0) | PbrAtlases.descriptor().capabilities();
            if ((required & ~available) == 0) {
                current = new GpuWorldScene(device.lockedImprovedTransparency());
            } else {
                LucioraDiagnostics.info("Terrain epoch L3 rejected for " + profile.pipelineId() + " missingCapabilities=0x" + Integer.toHexString(required & ~available));
            }
        }
        WorldScene.reload();
        LucioraDiagnostics.info("Terrain epoch L3=" + (current != null) + " veto=" + TerrainGate.evidence());
    }

    public static boolean isPrivateTerrainBuffer(GpuBuffer buffer) {
        var scene = current;
        if (scene == null || buffer == null || !ExtractionProfile.current().customTerrainLayout()) {
            return false;
        }
        for (int i = 0; i < scene.pages.size(); ++i) {
            var page = scene.pages.get(i);
            if (page.stream != 3 && (!scene.lockedOit || page.stream != ChunkSectionLayer.TRANSLUCENT.ordinal()) && page.buffer == buffer) {
                return true;
            }
        }
        return false;
    }

    public static void release(SectionGeometry geometry) {
        var scene = current;
        if (scene != null) {
            scene.retired.add(geometry);
        }
    }

    public void enqueue(SectionRenderDispatcher dispatcher, RenderSection section, CompiledSectionMesh mesh, ChunkSectionLayer layer, ByteBuffer vertices, ByteBuffer indices, Runnable notifyReady) {
        if (closed) {
            return;
        }
        boolean resort = vertices == null;
        SectionTicket ticket = mesh instanceof SectionTicket.Carrier carrier ? carrier.luciora$ticket() : null;
        long expectedNode;
        long expectedSlotGen;
        long expectedCompileGen;
        int originX;
        int originY;
        int originZ;
        if (ticket != null) {
            if (ticket.owner() != section) {
                return;
            }
            expectedNode = ticket.sectionNode();
            expectedSlotGen = ticket.slotGeneration();
            expectedCompileGen = ticket.compileGeneration();
            originX = ticket.originX();
            originY = ticket.originY();
            originZ = ticket.originZ();
        } else {
            expectedNode = section.getSectionNode();
            expectedSlotGen = section instanceof SectionTicket.Slot slot ? slot.luciora$slotGeneration() : 0L;
            expectedCompileGen = section instanceof SectionTicket.Slot slot ? slot.luciora$compileGeneration() : 0L;
            var origin = section.getRenderOrigin();
            originX = origin.getX();
            originY = origin.getY();
            originZ = origin.getZ();
        }
        TerrainStaging.Slice data;
        if (vertices != null) {
            var geometry = ((SectionGeometry.Carrier) mesh).luciora$geometry();
            int faces = geometry != null ? geometry.pendingFaces(layer) : 0;
            if (faces <= 0) {
                var draw = mesh.getSectionDraw(layer);
                faces = draw != null ? draw.indexCount() / 6 : 0;
            }
            if (faces <= 0) {
                return;
            }
            int layout = (lockedOit && layer == ChunkSectionLayer.TRANSLUCENT)
                ? ExtractionProfile.TERRAIN_LAYOUT_NATIVE_RAW
                : ExtractionProfile.current().terrainLayout();
            long packedBytes = NativeEnvironment.measureTerrainLayer(layout, layer.ordinal(), vertices.remaining(), faces);
            boolean extended = Pipelines.extendedTerrainColors();
            int faceCount = faces;
            data = staging.stagePacked(packedBytes, indices, dst -> {
                var packed = NativeEnvironment.packTerrainLayer(layout, layer.ordinal(), extended, MemorySegment.ofBuffer(vertices), faceCount, dst);
                if (geometry != null) {
                    geometry.recordPacked(layer, Math.toIntExact(packed.packedBytes()), faceCount, packed.ranges(), packed.format(), packed.bounds());
                }
                return packed.packedBytes();
            });
        } else {
            data = staging.stage(null, indices);
        }
        if (data == null) {
            return;
        }
        boolean published = false;
        try {
            var upload = new Upload(dispatcher, section, mesh, layer, expectedNode, expectedSlotGen, expectedCompileGen,
                originX, originY, originZ, resort, data, notifyReady);
            var listener = LucioraTelemetry.listener();
            long started = listener == null ? 0 : System.nanoTime();
            dispatcher.lock();
            try {
                if (listener != null) {
                    listener.onTerrainLock(false, System.nanoTime() - started);
                }
                // A worker owns the source buffers, but mesh liveness and publication still require the dispatcher.
                if (isValidUpload(upload)) {
                    if (!resort && section instanceof SectionTicket.Slot slot) {
                        slot.luciora$trackInflight(mesh);
                    }
                    synchronized (waiting) {
                        if (!closed && this == current) {
                            waiting.add(upload);
                            published = true;
                        }
                    }
                } else if (!resort) {
                    rejectStaleUpload(upload);
                }
            } finally {
                dispatcher.unlock();
            }
        } finally {
            if (!published) {
                data.close();
            }
        }
    }

    private static boolean isValidUpload(Upload upload) {
        var section = upload.section;
        if (section.getSectionNode() != upload.sectionNode || upload.mesh.getSectionDraw(upload.layer) == null) {
            return false;
        }
        if (section instanceof SectionTicket.Slot slot) {
            return slot.luciora$slotGeneration() == upload.slotGeneration
                && slot.luciora$acceptUpload(upload.mesh, upload.resort);
        }
        return !upload.resort || section.getSectionMesh() == upload.mesh;
    }

    private static boolean isCurrentEntry(Entry entry) {
        if (entry.section.getSectionNode() != entry.sectionNode) {
            return false;
        }
        return !(entry.section instanceof SectionTicket.Slot slot) || slot.luciora$slotGeneration() == entry.slotGeneration;
    }

    private static void rejectStaleUpload(Upload upload) {
        if (upload.section instanceof SectionTicket.Slot slot) {
            slot.luciora$rejectMesh(upload.mesh);
        } else if (upload.section.getSectionMesh() != upload.mesh) {
            upload.mesh.close();
        }
    }

    private Allocation write(ByteBuffer data, int stream) {
        var listener = LucioraTelemetry.listener();
        long started = listener == null ? 0 : System.nanoTime();
        int size = Math.addExact(data.remaining(), 15) & ~15;
        Allocation result = null;
        for (Page page : pages) {
            if (page.stream == stream && (result = page.allocate(size)) != null) {
                break;
            }
        }
        if (result == null) {
            var page = new Page(size, stream);
            pages.add(page);
            result = page.allocate(size);
        }
        // The command tape snapshots bytes into its fenced frame slot before the staging slice is released.
        RenderSystem.getDevice().createCommandEncoder().writeToBuffer(result.page.buffer.slice(result.offset, data.remaining()), data);
        if (listener != null) {
            listener.onTerrainWrite(System.nanoTime() - started);
        }
        return result;
    }

    private void upload(Upload upload) {
        var geometry = ((SectionGeometry.Carrier) upload.mesh).luciora$geometry();
        if (geometry == null || geometry.closed()) {
            return;
        }
        if (!isValidUpload(upload)) {
            if (!upload.resort) {
                rejectStaleUpload(upload);
                retire();
            }
            return;
        }
        var entry = geometry.entry;
        if (entry == null) {
            entry = new Entry(upload.section, geometry, upload.sectionNode, upload.slotGeneration,
                upload.originX, upload.originY, upload.originZ);
            geometry.entry = entry;
            loaded.put(geometry, entry);
        } else if (entry.section != upload.section || entry.sectionNode != upload.sectionNode || entry.slotGeneration != upload.slotGeneration) {
            return;
        }
        var slots = entry.allocations;
        int i = upload.layer.ordinal();
        if (upload.data.vertices() != null) {
            if (slots[i] != null) {
                slots[i].release();
            }
            // Vanilla hashes draw groups by buffer identity across both opaque layers.
            slots[i] = write(upload.data.vertices(), i);
        }
        if (upload.data.indices() != null) {
            var listener = LucioraTelemetry.listener();
            long started = listener == null ? 0 : System.nanoTime();
            int bytes = upload.data.indices().remaining();
            if (slots[3] != null) {
                slots[3].release();
            }
            slots[3] = write(upload.data.indices(), 3);
            if (listener != null) {
                listener.onTerrainIndices(bytes, 0, System.nanoTime() - started);
            }
        }
        var vertex = slots[i];
        var index = upload.layer == ChunkSectionLayer.TRANSLUCENT ? slots[3] : null;
        if (vertex == null) {
            return;
        }
        var slice = new RenderSectionBufferSlice(vertex.page.buffer, vertex.offset, index == null ? null : index.page.buffer, index == null ? 0L : index.offset);
        SectionGeometry.uploaded(upload.mesh, upload.layer, slice);
        upload.notifyReady.run();
        if (upload.section.getSectionMesh() == upload.mesh && isCurrentEntry(entry) && !entry.queued) {
            updates.add(entry);
            entry.queued = true;
        }
    }

    public void drain(SectionRenderDispatcher dispatcher) {
        var listener = LucioraTelemetry.listener();
        long started = listener == null ? 0 : System.nanoTime();
        dispatcher.lock();
        try {
            if (listener != null) {
                listener.onTerrainLock(true, System.nanoTime() - started);
            }
            retire();
            for (Upload upload; (upload = waiting.poll()) != null; ) {
                try (var data = upload.data) {
                    if (upload.dispatcher == dispatcher) {
                        upload(upload);
                    }
                }
            }
            retire();
        } finally {
            dispatcher.unlock();
        }
    }

    public void invalidateVisibility() {
        sourceSize = -1;
    }

    /**
     * The full ID stream never depends on how many binding sources the frontend needs.
     */
    public ObjectArrayList<RenderSection> drawSections(ObjectArrayList<RenderSection> visible) {
        visibility(visible);
        return draws;
    }

    // Vanilla clears before changing the list, even when the replacement has the same size.
    // Mesh replacement, page migration and an epoch reset can also change a cached ID or buffer.
    private void visibility(List<RenderSection> visible) {
        boolean ordered = WorldScene.orderedTerrain();
        if (sourceSize == visible.size() && singleTranslucent == ordered) {
            return;
        }
        draws.clear();
        visibleIdsUsed = 0;
        visibleFaces = 0;
        for (var page : pages) {
            page.visible = false;
        }
        if (visibleIds.length < visible.size()) {
            visibleIds = new int[Math.max(visible.size(), visibleIds.length * 2)];
        }
        boolean solid = false;
        boolean cutout = false;
        boolean translucent = false;
        for (int i = 0; i < visible.size(); i++) {
            var section = visible.get(i);
            if (!(section.getSectionMesh() instanceof SectionGeometry.Carrier carrier)) {
                continue;
            }
            var geometry = carrier.luciora$geometry();
            if (geometry == null || geometry.closed()) {
                continue;
            }
            var entry = geometry.entry;
            if (entry == null || entry.id == 0 || entry.section != section || !isCurrentEntry(entry)) {
                continue;
            }
            visibleIds[visibleIdsUsed++] = entry.id;
            visibleFaces += geometry.drawableFaces();
            boolean hasSolid = entry.markVisible(ChunkSectionLayer.SOLID);
            boolean hasCutout = entry.markVisible(ChunkSectionLayer.CUTOUT);
            boolean hasTranslucent = entry.markVisible(ChunkSectionLayer.TRANSLUCENT);
            if (hasTranslucent && (!ordered || !translucent) || !solid && hasSolid || !cutout && hasCutout) {
                draws.add(section);
                solid |= hasSolid;
                cutout |= hasCutout;
                translucent |= hasTranslucent;
            }
        }
        sourceSize = visible.size();
        singleTranslucent = ordered;
    }

    // A release can arrive between the upload drain and extraction. Remove it before sealing the visible ID set.
    private void retire() {
        for (SectionGeometry geometry; (geometry = retired.poll()) != null; ) {
            var entry = loaded.remove(geometry);
            if (entry == null) {
                continue;
            }
            geometry.entry = null;
            if (entry.id != 0) {
                invalidateVisibility();
            }
            for (var allocation : entry.allocations) {
                if (allocation != null) {
                    allocation.release();
                }
            }
        }
    }

    int capacity() {
        retire();
        return loaded.size();
    }

    void extract(List<RenderSection> visible, SceneFrameWriter writer) {
        long generation = TerrainResidency.WORLD.epoch();
        if (epoch != generation) {
            epoch = generation;
            invalidateVisibility();
            for (var entry : loaded.values()) {
                if (entry.id == 0) {
                    continue;
                }
                entry.id = 0;
                if (!entry.queued) {
                    updates.add(entry);
                    entry.queued = true;
                }
            }
        }
        for (int i = 0; i < updates.size(); i++) {
            var entry = updates.get(i);
            entry.queued = false;
            var geometry = entry.geometry;
            if (geometry.entry != entry || !isCurrentEntry(entry) || !(entry.section.getSectionMesh() instanceof SectionGeometry.Carrier carrier) || carrier.luciora$geometry() != geometry) {
                continue;
            }
            long fade = ((RenderSectionAccessor) entry.section).luciora$uploadedTime();
            int id = geometry.synchronize(fade);
            if (id == 0) {
                continue;
            }
            entry.id = id;
            invalidateVisibility();
            writer.upsertSection(id, entry.originX, entry.originY, entry.originZ, fade, geometry.bounds());
            VanillaTerrainAdapter.writeLayers(writer, geometry);
        }
        updates.clear();
        visibility(visible);
        for (var page : pages) {
            if (page.visible) {
                SceneResources.seen(page.buffer, writer.frame());
            } else if (page.usedBytes > 0) {
                SceneResources.residentBuffer(page.buffer);
            }
        }
        if (SceneResources.VERIFY) {
            verifyVisibility(visible);
        }
        var terrainObserver = SceneTelemetry.terrainObserver();
        if (terrainObserver != null) {
            reportTerrainStages(terrainObserver);
        }
        writer.visibleSections(visibleIds, visibleIdsUsed, visibleFaces);
    }

    private static int residentLayerMask(SectionGeometry geometry) {
        int mask = 0;
        if (geometry.resident(ChunkSectionLayer.SOLID) != null) {
            mask |= 1;
        }
        if (geometry.resident(ChunkSectionLayer.CUTOUT) != null) {
            mask |= 2;
        }
        var translucent = geometry.resident(ChunkSectionLayer.TRANSLUCENT);
        if (translucent != null && translucent.indexId() != 0) {
            mask |= 4;
        }
        return mask;
    }

    private void reportTerrainStages(SceneTelemetry.TerrainObserver observer) {
        long[] residentNodes = new long[loaded.size()];
        int[] residentMasks = new int[loaded.size()];
        int residentCount = 0;
        var byId = new Int2ObjectOpenHashMap<Entry>(loaded.size());
        for (var entry : loaded.values()) {
            if (entry.id != 0 && !entry.geometry.closed() && isCurrentEntry(entry)) {
                int mask = residentLayerMask(entry.geometry);
                if (mask != 0) {
                    residentNodes[residentCount] = entry.sectionNode;
                    residentMasks[residentCount] = mask;
                    residentCount++;
                    byId.put(entry.id, entry);
                }
            }
        }
        // Directly inspect the exact visibleIds stream written to SceneFrameWriter rather than re-deriving from visible.
        long[] visibleNodes = new long[visibleIdsUsed];
        int[] visibleMasks = new int[visibleIdsUsed];
        int visibleCount = 0;
        int invalidVisibleIds = 0;
        var seenIds = new IntOpenHashSet(visibleIdsUsed);
        for (int i = 0; i < visibleIdsUsed; i++) {
            int id = visibleIds[i];
            if (id == 0 || !seenIds.add(id)) {
                invalidVisibleIds++;
                continue;
            }
            var entry = byId.get(id);
            if (entry == null || entry.geometry.closed() || !isCurrentEntry(entry)) {
                invalidVisibleIds++;
                continue;
            }
            int mask = residentLayerMask(entry.geometry);
            if (mask == 0) {
                invalidVisibleIds++;
                continue;
            }
            visibleNodes[visibleCount] = entry.sectionNode;
            visibleMasks[visibleCount] = mask;
            visibleCount++;
        }
        observer.extractedTerrain(residentNodes, residentMasks, residentCount, visibleNodes, visibleMasks, visibleCount, invalidVisibleIds);
    }

    private void verifyVisibility(List<RenderSection> visible) {
        int count = 0;
        for (var section : visible) {
            if (section.getSectionMesh() instanceof SectionGeometry.Carrier carrier) {
                var geometry = carrier.luciora$geometry();
                if (geometry == null || geometry.drawableFaces() == 0) {
                    continue;
                }
                var entry = geometry.entry;
                if (entry == null || loaded.get(geometry) != entry || entry.section != section || count >= visibleIdsUsed || visibleIds[count++] != entry.id) {
                    throw new IllegalStateException("Terrain visibility differs from the vanilla draw order");
                }
                VanillaTerrainAdapter.referenceLayers(geometry);
            }
        }
        if (singleTranslucent && draws.size() > 3) {
            throw new IllegalStateException("More binding sources than managed terrain layers");
        }
        if (count != visibleIdsUsed) {
            throw new IllegalStateException("Stale visible terrain IDs");
        }
    }

    private void close() {
        synchronized (waiting) {
            closed = true;
            for (Upload upload; (upload = waiting.poll()) != null; ) {
                upload.data.close();
            }
        }
        for (var entry : loaded.values()) {
            entry.geometry.entry = null;
        }
        loaded.clear();
        staging.close();
        for (Page page : pages) {
            page.buffer.close();
        }
    }
}
