package dev.luciora.client.terrain;

import static net.minecraft.client.renderer.chunk.ChunkSectionLayer.SOLID;
import static net.minecraft.client.renderer.chunk.ChunkSectionLayer.TRANSLUCENT;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertSame;

import com.mojang.renderpearl.api.buffers.GpuBuffer;
import com.mojang.renderpearl.api.buffers.GpuBufferSlice;
import dev.luciora.bridge.SceneFrameWriter;
import dev.luciora.client.SceneResources;

import java.util.BitSet;
import java.util.concurrent.Phaser;

import net.minecraft.client.renderer.chunk.SectionRenderDispatcher.RenderSectionBufferSlice;
import org.junit.jupiter.api.AfterEach;
import org.junit.jupiter.api.BeforeEach;
import org.junit.jupiter.api.Test;

final class SectionGeometryTest {
    private static final class Buffer implements GpuBuffer, SceneResources.Tracked {
        private long frame;
        private long id;

        @Override
        public long luciora$id() {
            return id;
        }

        @Override
        public void luciora$id(long value) {
            id = value;
        }

        @Override
        public long luciora$seenFrame() {
            return frame;
        }

        @Override
        public void luciora$seenFrame(long value) {
            frame = value;
        }

        @Override
        public long size() {
            return 4096;
        }

        @Override
        public int usage() {
            return 0;
        }

        @Override
        public boolean isClosed() {
            return false;
        }

        @Override
        public void close() {
        }

        @Override
        public GpuBufferSlice.MappedView map(long offset, long length, boolean read, boolean write) {
            throw new AssertionError();
        }
    }

    private static final SceneFrameWriter.Atlases ATLAS = new SceneFrameWriter.Atlases(1, 0, 0, 1, 1, 1);
    private final TerrainResidency pool = TerrainResidency.WORLD;
    private final SceneFrameWriter writer = new SceneFrameWriter();
    private final Buffer vertices = new Buffer();
    private final Buffer indices = new Buffer();
    private final SectionGeometry geometry = new SectionGeometry();

    private static SectionGeometry.Resident resident(Buffer vertex, Buffer index, long offset) {
        return new SectionGeometry.Resident(new SectionGeometry.Layer(160, 1, new int[14]), new RenderSectionBufferSlice(vertex, 16, index, offset), 1, index == null ? 0 : 2, index == null ? 0 : 12, 6);
    }

    @BeforeEach
    void start() {
        pool.reset();
        pool.begin(writer, 1, 1, ATLAS, 2);
    }

    @AfterEach
    void stop() {
        pool.reset();
        writer.close();
    }

    @Test
    void resortKeepsVertexAndSlotWhileWaitingForNewIndex() {
        geometry.uploaded(TRANSLUCENT, resident(vertices, indices, 8));
        assertEquals(1, geometry.synchronize(10));
        geometry.seen(1);
        geometry.freed(indices, 0);
        assertEquals(1, geometry.cleanId(10));
        geometry.freed(indices, 8);
        assertEquals(0, geometry.cleanId(10));
        assertEquals(1, geometry.totalFaces());
        assertEquals(0, geometry.drawableFaces());
        assertNull(geometry.resident(TRANSLUCENT));
        assertEquals(0, geometry.synchronize(10));
        pool.begin(writer, 2, 1, ATLAS, 2);
        assertEquals(2, pool.acquire());
        var replacement = new Buffer();
        var resorted = resident(vertices, replacement, 24);
        geometry.uploaded(TRANSLUCENT, resorted);
        assertEquals(1, geometry.synchronize(10));
        assertEquals(1, geometry.cleanId(10));
        assertEquals(1, geometry.drawableFaces());
        assertSame(resorted, geometry.resident(TRANSLUCENT));
        geometry.seen(2);
        assertEquals(1, indices.frame);
        assertEquals(2, vertices.frame);
        assertEquals(2, replacement.frame);
        geometry.freed(vertices, 16);
        geometry.close();
        assertEquals(1, pool.acquire());
        assertEquals(3, pool.acquire());
    }

    @Test
    void mixedSectionExportsOnlyDrawableLayersAndUpdatesHeapReferences() {
        var solid = new Buffer();
        geometry.uploaded(SOLID, resident(solid, null, 0));
        geometry.uploaded(TRANSLUCENT, resident(vertices, indices, 8));
        int id = geometry.synchronize(20);
        geometry.freed(indices, 8);
        assertEquals(2, geometry.totalFaces());
        assertEquals(1, geometry.drawableFaces());
        assertEquals(id, geometry.synchronize(20));
        geometry.seen(1);
        assertEquals(1, solid.frame);
        assertEquals(0, vertices.frame);
        assertEquals(0, indices.frame);
        geometry.freed(vertices, 16);
        assertEquals(1, geometry.totalFaces());
        assertEquals(id, geometry.synchronize(20));
        assertEquals(0, geometry.cleanId(21));
        geometry.freed(solid, 16);
        assertEquals(id, pool.acquire());
    }

    @Test
    void concurrentCloseAndFreeRecycleEachIdExactlyOnce() throws InterruptedException {
        var meshes = new SectionGeometry[512];
        var water = resident(vertices, indices, 8);
        for (int i = 0; i < meshes.length; ++i) {
            var mesh = new SectionGeometry();
            meshes[i] = mesh;
            mesh.uploaded(TRANSLUCENT, water);
            assertEquals(i + 1, mesh.synchronize(10));
        }
        var barrier = new Phaser(2);
        var worker = Thread.ofPlatform().start(() -> {
            for (var mesh : meshes) {
                barrier.arriveAndAwaitAdvance();
                mesh.close();
            }
        });
        for (var mesh : meshes) {
            barrier.arriveAndAwaitAdvance();
            mesh.freed(vertices, 16);
        }
        worker.join();
        pool.begin(writer, 2, 1, ATLAS, 2);
        var seen = new BitSet();
        for (var mesh : meshes) {
            mesh.uploaded(TRANSLUCENT, water);
            assertEquals(0, mesh.synchronize(10));
            int id = pool.acquire();
            assertFalse(seen.get(id));
            seen.set(id);
        }
        assertEquals(meshes.length + 1, pool.acquire());
    }
}
