package dev.luciora.client.terrain;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.IdentityHashMap;
import java.util.TreeMap;
import java.util.concurrent.ConcurrentLinkedQueue;

import com.mojang.blaze3d.systems.RenderSystem;
import com.mojang.renderpearl.api.buffers.GpuBuffer;
import dev.luciora.bridge.SceneFrameWriter;
import dev.luciora.client.SceneResources;
import dev.luciora.client.WorldScene;
import dev.luciora.client.mixin.terrain.RenderSectionAccessor;
import dev.luciora.client.renderpearl.LucioraGpuDevice;
import dev.luciora.client.world.Pipelines;
import dev.luciora.diagnostics.LucioraDiagnostics;
import it.unimi.dsi.fastutil.objects.ObjectArrayList;
import net.minecraft.client.renderer.chunk.ChunkSectionLayer;
import net.minecraft.client.renderer.chunk.CompiledSectionMesh;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher.RenderSection;
import net.minecraft.client.renderer.chunk.SectionRenderDispatcher.RenderSectionBufferSlice;

/** Workers own staging bytes until publication. Only the render thread mutates page ranges. */
public final class GpuWorldScene {
    private static volatile GpuWorldScene current;
    private final ConcurrentLinkedQueue<Upload> waiting = new ConcurrentLinkedQueue<>();
    private final ConcurrentLinkedQueue<SectionGeometry> retired = new ConcurrentLinkedQueue<>();
    private final IdentityHashMap<SectionGeometry, Entry> loaded = new IdentityHashMap<>();
    private final ArrayList<Page> pages = new ArrayList<>();
    private final ArrayList<Entry> active = new ArrayList<>();
    private final ArrayList<Entry> updates = new ArrayList<>();
    private int[] ids = new int[256];
    private long faces;
    private long epoch;
    private final ObjectArrayList<RenderSection> draws = new ObjectArrayList<>();
    private int visibleCount = -1;
    private volatile boolean closed;

    private GpuWorldScene() {
    }

    private record Upload(SectionRenderDispatcher dispatcher, RenderSection section, CompiledSectionMesh mesh,
                          ChunkSectionLayer layer, Arena arena, ByteBuffer vertices, ByteBuffer indices, Runnable notifyReady) {
    }

    private static final class Entry {
        final RenderSection section;
        final SectionGeometry geometry;
        final Allocation[] allocations = new Allocation[4];
        int slot = -1;
        int faces;
        boolean queued;

        Entry(RenderSection section, SectionGeometry geometry) {
            this.section = section;
            this.geometry = geometry;
        }

        void references(int delta) {
            for (var allocation : allocations) {
                if (allocation != null) {
                    allocation.page.references += delta;
                }
            }
        }
    }

    private record Allocation(Page page, int offset, int size) {
        void release() {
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
        int references;

        Page(int minimum, int stream) {
            this.stream = stream;
            boolean index = stream == 3;
            int capacity = Math.max(minimum, index ? 4 << 20 : 16 << 20);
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
                    return new Allocation(this, offset, size);
                }
            }
            return null;
        }
    }

    public static GpuWorldScene current() {
        return current;
    }

    /** Invoked exclusively at setLevel or before vanilla allChanged on successful resource reload. */
    public static void epoch(boolean entering) {
        var old = current;
        current = null;
        if (old != null) {
            old.close();
        }
        if (!entering || !WorldScene.MANAGED || !(RenderSystem.tryGetDevice() instanceof LucioraGpuDevice)) {
            return;
        }
        if (TerrainGate.allowElision() && Pipelines.cleanTerrain()) {
            current = new GpuWorldScene();
        }
        WorldScene.reload();
        LucioraDiagnostics.info("Terrain epoch L3=" + (current != null) + " veto=" + TerrainGate.evidence());
    }

    public static void release(SectionGeometry geometry) {
        var scene = current;
        if (scene != null) {
            scene.retired.add(geometry);
        }
    }

    private static ByteBuffer copy(Arena arena, ByteBuffer source) {
        return source == null ? null : arena.allocate(source.remaining(), 16).copyFrom(MemorySegment.ofBuffer(source)).asByteBuffer();
    }

    public void enqueue(SectionRenderDispatcher dispatcher, RenderSection section, CompiledSectionMesh mesh,
                        ChunkSectionLayer layer, ByteBuffer vertices, ByteBuffer indices, Runnable notifyReady) {
        var arena = Arena.ofShared();
        try {
            var upload = new Upload(dispatcher, section, mesh, layer, arena, copy(arena, vertices), copy(arena, indices), notifyReady);
            synchronized (waiting) {
                if (!closed) {
                    waiting.add(upload);
                    return;
                }
            }
        } catch (RuntimeException | Error failure) {
            arena.close();
            throw failure;
        }
        arena.close();
    }

    private Allocation write(ByteBuffer data, int stream) {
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
        // The command tape snapshots bytes into its fenced frame slot before the shared arena closes.
        RenderSystem.getDevice().createCommandEncoder().writeToBuffer(result.page.buffer.slice(result.offset, data.remaining()), data);
        return result;
    }

    private void upload(Upload upload) {
        var geometry = ((SectionGeometry.Carrier) upload.mesh).luciora$geometry();
        if (geometry == null || geometry.closed()) {
            return;
        }
        var entry = loaded.computeIfAbsent(geometry, key -> new Entry(upload.section, key));
        if (entry.slot >= 0) {
            entry.references(-1);
        }
        var slots = entry.allocations;
        int i = upload.layer.ordinal();
        if (upload.vertices != null) {
            if (slots[i] != null) {
                slots[i].release();
            }
            // Vanilla hashes draw groups by buffer identity across both opaque layers.
            slots[i] = write(upload.vertices, i);
        }
        if (upload.indices != null) {
            if (slots[3] != null) {
                slots[3].release();
            }
            slots[3] = write(upload.indices, 3);
        }
        if (entry.slot >= 0) {
            entry.references(1);
        }
        var vertex = slots[i];
        var index = upload.layer == ChunkSectionLayer.TRANSLUCENT ? slots[3] : null;
        if (vertex == null) {
            return;
        }
        var slice = new RenderSectionBufferSlice(vertex.page.buffer, vertex.offset,
                index == null ? null : index.page.buffer, index == null ? 0L : index.offset);
        SectionGeometry.uploaded(upload.mesh, upload.layer, slice);
        upload.notifyReady.run();
        if (upload.section.getSectionMesh() == upload.mesh && !entry.queued) {
            updates.add(entry);
            entry.queued = true;
        }
    }

    public void drain(SectionRenderDispatcher dispatcher) {
        dispatcher.lock();
        try {
            retire();
            for (Upload upload; (upload = waiting.poll()) != null;) {
                try (var arena = upload.arena) {
                    if (upload.dispatcher == dispatcher) {
                        upload(upload);
                    }
                }
            }
        } finally {
            dispatcher.unlock();
        }
    }

    public void invalidateVisibility() {
        visibleCount = -1;
    }

    /** Preserve the visible order of all translucent draws and one binding source per opaque layer. */
    public ObjectArrayList<RenderSection> drawSections(ObjectArrayList<RenderSection> visible) {
        if (visibleCount == visible.size()) {
            return draws;
        }
        draws.clear();
        boolean solid = false;
        boolean cutout = false;
        for (int i = 0; i < visible.size(); i++) {
            var section = visible.get(i);
            if (!(section.getSectionMesh() instanceof SectionGeometry.Carrier carrier)) {
                continue;
            }
            var geometry = carrier.luciora$geometry();
            if (geometry == null) {
                continue;
            }
            boolean takeSolid = !solid && geometry.resident(ChunkSectionLayer.SOLID) != null;
            boolean takeCutout = !cutout && geometry.resident(ChunkSectionLayer.CUTOUT) != null;
            if (takeSolid || takeCutout || geometry.resident(ChunkSectionLayer.TRANSLUCENT) != null) {
                draws.add(section);
                solid |= takeSolid;
                cutout |= takeCutout;
            }
        }
        visibleCount = visible.size();
        return draws;
    }

    // A release can arrive between the upload drain and extraction. Remove it before sealing the visible ID set.
    private void retire() {
        for (SectionGeometry geometry; (geometry = retired.poll()) != null;) {
            var entry = loaded.remove(geometry);
            if (entry == null) {
                continue;
            }
            if (entry.slot >= 0) {
                int slot = entry.slot;
                var last = active.removeLast();
                if (slot < active.size()) {
                    ids[slot] = ids[last.slot];
                    last.slot = slot;
                    active.set(slot, last);
                }
                entry.references(-1);
                entry.slot = -1;
                faces -= entry.faces;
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

    void extract(SceneFrameWriter writer) {
        long generation = TerrainResidency.WORLD.epoch();
        if (epoch != generation) {
            epoch = generation;
            for (var entry : active) {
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
            if (loaded.get(geometry) != entry || !(entry.section.getSectionMesh() instanceof SectionGeometry.Carrier carrier)
                    || carrier.luciora$geometry() != geometry) {
                continue;
            }
            long fade = ((RenderSectionAccessor) entry.section).luciora$uploadedTime();
            int id = geometry.synchronize(fade);
            if (id == 0) {
                continue;
            }
            if (entry.slot < 0) {
                if (active.size() == ids.length) {
                    ids = Arrays.copyOf(ids, ids.length * 2);
                }
                entry.slot = active.size();
                active.add(entry);
                entry.references(1);
                invalidateVisibility();
            }
            ids[entry.slot] = id;
            faces += geometry.drawableFaces() - entry.faces;
            entry.faces = geometry.drawableFaces();
            var origin = entry.section.getRenderOrigin();
            writer.upsertSection(id, origin.getX(), origin.getY(), origin.getZ(), fade, geometry.bounds());
            VanillaTerrainAdapter.layers(writer, geometry, true);
        }
        updates.clear();
        for (var page : pages) {
            if (page.references > 0) {
                SceneResources.seen(page.buffer, writer.frame());
            }
        }
        if (SceneResources.VERIFY) {
            for (var entry : active) {
                VanillaTerrainAdapter.layers(writer, entry.geometry, false);
            }
        }
        writer.visibleSections(ids, active.size(), faces);
    }

    private void close() {
        synchronized (waiting) {
            closed = true;
            for (Upload upload; (upload = waiting.poll()) != null;) {
                upload.arena.close();
            }
        }
        for (Page page : pages) {
            page.buffer.close();
        }
    }
}
