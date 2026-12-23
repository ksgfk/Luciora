package dev.luciora.bridge;

import static java.lang.foreign.ValueLayout.ADDRESS;
import static java.lang.foreign.ValueLayout.JAVA_FLOAT;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;

import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.util.List;

import dev.luciora.diagnostics.SurfaceMaterial;

public final class NativeSceneSink implements AutoCloseable {
    static final int STATS_SIZE = 168;
    static final int MATERIAL_SIZE = 52;
    static final int MESH_SIZE = 56;
    static final int RIGID_VERTEX_SIZE = 32;
    private final NativeBindings bindings;
    private final Arena arena = Arena.ofShared();
    private final MemorySegment output = arena.allocate(STATS_SIZE, 8);
    private final MemorySegment mesh = arena.allocate(MESH_SIZE, 8);
    private final MemorySegment handle;

    /** Heap counts include side streams. Culled faces count directional buckets across all layers. */
    public record Stats(int sections, long frame, long epoch, long accepted, long errors, long faces,
                        long solid, long culled, int heaps, int visibleMask, int compact, int translucent, DrawStats draws,
                        QuadStats quads, int materialCount, int taggedSemanticDraws, int taggedRigidInstances, int pbrAtlasFlags,
                        int residentSections) {
    }

    public record QuadStats(long rigid, long particles, long fallback) {
    }

    public record DrawStats(int lit, int vfx, int ui, int viewModel, int gui, int semantic, int opaque,
                            int projectionMatches, int inlineGlint, int oit) {
        public static final DrawStats EMPTY = new DrawStats(0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
    }

    NativeSceneSink(NativeBindings bindings) {
        this.bindings = bindings;
        try {
            check((int) bindings.create.invokeExact(output));
            handle = output.get(ADDRESS, 0);
        } catch (Throwable failure) {
            arena.close();
            throw NativeBindings.propagate(failure);
        }
    }

    private static void check(int status) {
        if (status != NativeBindings.OK) {
            throw new IllegalStateException("Luciora scene validation failed. See native log.");
        }
    }

    private MemorySegment live() {
        if (!arena.scope().isAlive()) {
            throw new IllegalStateException("Scene sink closed");
        }
        return handle;
    }

    public synchronized void registerBuffer(long id, long capacity) {
        register(id, 1, capacity);
    }

    public synchronized void registerTexture(long id) {
        register(id, 2, 0L);
    }

    private void register(long id, int kind, long capacity) {
        if (capacity < 0) {
            throw new IllegalArgumentException("Negative buffer size");
        }
        try {
            check((int) bindings.register.invokeExact(live(), id, kind, capacity));
        } catch (Throwable failure) {
            throw NativeBindings.propagate(failure);
        }
    }

    public synchronized void unregister(long id) {
        try {
            check((int) bindings.unregister.invokeExact(live(), id));
        } catch (Throwable failure) {
            throw NativeBindings.propagate(failure);
        }
    }

    /** Same 52-byte descriptor in either the tightly packed scene ABI or a padded GPU record. */
    public static void writeMaterial(MemorySegment data, long base, SurfaceMaterial material) {
        data.set(JAVA_INT, base, MATERIAL_SIZE);
        data.set(JAVA_INT, base + 4, material.archetype().ordinal());
        data.set(JAVA_INT, base + 8, material.translucencyFamily().ordinal());
        data.set(JAVA_INT, base + 12, material.windMode().ordinal());
        data.set(JAVA_FLOAT, base + 16, material.roughness());
        data.set(JAVA_FLOAT, base + 20, material.metallic());
        data.set(JAVA_FLOAT, base + 24, material.reflectance());
        data.set(JAVA_FLOAT, base + 28, material.emission());
        data.set(JAVA_FLOAT, base + 32, material.porosity());
        data.set(JAVA_FLOAT, base + 36, material.subsurface());
        data.set(JAVA_FLOAT, base + 40, material.upwardNormalWeight());
        data.set(JAVA_FLOAT, base + 44, material.windStrength());
        data.set(JAVA_FLOAT, base + 48, material.reactiveWeight());
    }

    public synchronized void setMaterialTable(List<SurfaceMaterial> materials) {
        int count = materials.size();
        if (count > 65535) {
            throw new IllegalArgumentException("Material table exceeds uint16 limit");
        }
        try (Arena temporary = Arena.ofConfined()) {
            MemorySegment data = temporary.allocate((long) MATERIAL_SIZE * count, 4);
            long base = 0;
            for (var material : materials) {
                writeMaterial(data, base, material);
                base += MATERIAL_SIZE;
            }
            check((int) bindings.setMaterialTable.invokeExact(live(), data, count));
        } catch (Throwable failure) {
            throw NativeBindings.propagate(failure);
        }
    }

    public synchronized void upsertRigidMesh(int id, int quads, float[] bounds, float[] vertices) {
        try (Arena temporary = Arena.ofConfined()) {
            mesh.set(JAVA_INT, 0, MESH_SIZE);
            mesh.set(JAVA_INT, 4, id);
            mesh.set(JAVA_INT, 8, quads);
            MemorySegment.copy(bounds, 0, mesh, JAVA_FLOAT, 16, 6);
            MemorySegment data = temporary.allocateFrom(JAVA_FLOAT, vertices);
            mesh.set(ADDRESS, 40, data);
            mesh.set(JAVA_LONG, 48, data.byteSize());
            check((int) bindings.upsertRigidMesh.invokeExact(live(), mesh));
        } catch (Throwable failure) {
            throw NativeBindings.propagate(failure);
        }
    }

    public synchronized void removeRigidMesh(int id) {
        try {
            check((int) bindings.removeRigidMesh.invokeExact(live(), id));
        } catch (Throwable failure) {
            throw NativeBindings.propagate(failure);
        }
    }

    public synchronized void submit(SceneFrameWriter writer) {
        try {
            check((int) bindings.submit.invokeExact(live(), writer.packet()));
        } catch (Throwable failure) {
            throw NativeBindings.propagate(failure);
        }
    }

    public synchronized Stats stats() {
        try {
            output.set(JAVA_INT, 0, STATS_SIZE);
            check((int) bindings.stats.invokeExact(live(), output));
            return new Stats(output.get(JAVA_INT, 4), output.get(JAVA_LONG, 8), output.get(JAVA_LONG, 16),
                    output.get(JAVA_LONG, 24), output.get(JAVA_LONG, 32), output.get(JAVA_LONG, 40),
                    output.get(JAVA_LONG, 48), output.get(JAVA_LONG, 56), output.get(JAVA_INT, 64),
                    output.get(JAVA_INT, 68), output.get(JAVA_INT, 72), output.get(JAVA_INT, 76),
                    new DrawStats(output.get(JAVA_INT, 80), output.get(JAVA_INT, 84), output.get(JAVA_INT, 88),
                            output.get(JAVA_INT, 92), output.get(JAVA_INT, 96), output.get(JAVA_INT, 100),
                            output.get(JAVA_INT, 104), output.get(JAVA_INT, 108), output.get(JAVA_INT, 112),
                            output.get(JAVA_INT, 116)),
                    new QuadStats(output.get(JAVA_LONG, 120), output.get(JAVA_LONG, 128), output.get(JAVA_LONG, 136)),
                    output.get(JAVA_INT, 144), output.get(JAVA_INT, 148), output.get(JAVA_INT, 152), output.get(JAVA_INT, 156),
                    output.get(JAVA_INT, 160));
        } catch (Throwable failure) {
            throw NativeBindings.propagate(failure);
        }
    }

    @Override
    public synchronized void close() {
        if (arena.scope().isAlive()) {
            bindings.release(handle);
            arena.close();
        }
    }
}
