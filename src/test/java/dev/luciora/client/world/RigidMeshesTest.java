package dev.luciora.client.world;

import static java.lang.foreign.ValueLayout.JAVA_FLOAT;
import static java.lang.foreign.ValueLayout.JAVA_INT;
import static java.lang.foreign.ValueLayout.JAVA_LONG;
import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertNull;
import static org.junit.jupiter.api.Assertions.assertSame;
import static org.junit.jupiter.api.Assertions.assertTrue;

import java.util.Arrays;
import java.util.List;
import java.util.Map;
import java.util.Set;

import com.mojang.blaze3d.vertex.BufferBuilder;
import com.mojang.blaze3d.vertex.ByteBufferBuilder;
import com.mojang.blaze3d.vertex.DefaultVertexFormat;
import com.mojang.renderpearl.api.pipeline.PrimitiveTopology;
import dev.luciora.bridge.DrawWriter;
import dev.luciora.bridge.DrawWriter.Material;
import dev.luciora.bridge.DrawWriter.Slice;
import dev.luciora.bridge.DrawWriter.Surface;
import dev.luciora.bridge.DrawWriter.UvRect;
import net.minecraft.client.model.geom.ModelPart;
import net.minecraft.client.renderer.SpriteCoordinateExpander;
import net.minecraft.client.renderer.texture.MissingTextureAtlasSprite;
import net.minecraft.client.renderer.texture.TextureAtlasSprite;
import net.minecraft.client.renderer.texture.UvMapping;
import net.minecraft.core.Direction;
import org.joml.Matrix4f;
import org.joml.Vector3f;
import org.junit.jupiter.api.Test;

final class RigidMeshesTest {
    private final ModelPart part = new ModelPart(List.of(), Map.of());
    private final RigidMeshes.Mesh mesh = new RigidMeshes.Mesh(1, 2, new float[]{-1, 0, 0, 2, 1, 1});
    private final Surface surface = new Surface(0, new Material(0, 2, 0, 0, 36), 1, 0, 0, 0,
            new Matrix4f().get(new float[36]), 0);

    @Test
    void measuresInflatedMirroredFacesOnceAndRetiresTheModelSet() {
        var registry = new RigidMeshes();
        assertNull(registry.get(part, List.of()));
        var cube = new ModelPart.Cube(0, 0, 0, 0, 0, 16, 8, 4, 1, 2, 3, true, 64, 64, Set.of(Direction.UP, Direction.DOWN));
        var model = new ModelPart(List.of(cube), Map.of());
        var registered = registry.get(model, List.of(cube));
        assertEquals(2, registered.quads());
        assertArrayEquals(new float[]{-1F / 16, -2F / 16, -3F / 16, 17F / 16, 10F / 16, 7F / 16}, registered.local());
        assertSame(registered, registry.get(model, List.of(cube)));
        registry.clear();
        assertTrue(registry.get(model, List.of(cube)).id() > registered.id());
        cube.polygons[0] = new ModelPart.Polygon(new ModelPart.Vertex[3], new Vector3f());
        assertNull(registry.get(part, List.of(cube)));
    }

    @Test
    void packsInflatedFacesInCompileOrderWithMirroredNormalsAndLocalUvs() {
        var cube = new ModelPart.Cube(2, 4, 0, 0, 0, 16, 8, 4, 1, 2, 3, true, 64, 64, Set.of(Direction.WEST, Direction.EAST));
        var other = new ModelPart.Cube(0, 0, 8, 8, 8, 2, 2, 2, 0, 0, 0, false, 16, 16, Set.of(Direction.UP));
        var cubes = List.of(cube, other);
        float[] data = RigidMeshes.inspect(cubes, 1).vertices();
        assertEquals(3 * 4 * 8, data.length);
        assertEquals(17F / 16, data[0]);
        assertEquals(1F, data[3]);
        assertEquals(-1F, data[32 + 3]);
        int i = 0;
        for (var source : cubes) {
            for (var face : source.polygons) {
                for (var v : face.vertices()) {
                    var n = face.normal();
                    assertArrayEquals(new float[]{v.worldX(), v.worldY(), v.worldZ(), n.x(), n.y(), n.z(), v.u(), v.v()},
                            Arrays.copyOfRange(data, i, i + 8));
                    i += 8;
                }
            }
        }
        var vertices = other.polygons[0].vertices();
        for (var normal : List.of(new Vector3f(), new Vector3f(Float.NaN))) {
            other.polygons[0] = new ModelPart.Polygon(vertices, normal);
            assertNull(RigidMeshes.inspect(cubes, 2));
        }
        other.polygons[0] = new ModelPart.Polygon(vertices, new Vector3f(0, 1, 0));
        vertices[3] = vertices[3].remap(0, Float.NaN);
        assertNull(RigidMeshes.inspect(cubes, 2));
        vertices[3] = new ModelPart.Vertex(Float.POSITIVE_INFINITY, 0, 0, 0, 0);
        assertNull(RigidMeshes.inspect(cubes, 2));
    }

    @Test
    void preservesAtlasAndDirectUvsAroundAnUnknownMappingSlice() {
        try (var bytes = new ByteBufferBuilder(256);
             var sprite = new TextureAtlasSprite(MissingTextureAtlasSprite.getLocation(), MissingTextureAtlasSprite.create(),
                     128, 64, 15, 31, 1) { };
             var writer = new DrawWriter()) {
            var builder = new BufferBuilder(bytes, PrimitiveTopology.QUADS, DefaultVertexFormat.ENTITY);
            var atlas = new SpriteCoordinateExpander(builder, sprite);
            var unknown = new SpriteCoordinateExpander(builder, new UvMapping() {
                @Override
                public float getU(float u) {
                    return u * u;
                }

                @Override
                public float getV(float v) {
                    return v;
                }
            });
            var batch = new RigidBatch();
            batch.append(0, 8, 0, part, mesh, new Matrix4f(), -1, 0, 0, ModelCapture.uvRect(atlas));
            assertNull(ModelCapture.uvRect(unknown));
            batch.append(16, 24, 0, part, mesh, new Matrix4f(), -1, 0, 0, ModelCapture.uvRect(builder));
            assertEquals(3, batch.emit(writer, surface, new Slice(10, 0, 24 * 36), Slice.EMPTY, 0, 24, new PoseHistory()));
            var stream = writer.geometry();
            assertEquals(192, stream.rigidStride());
            assertEquals(384, stream.rigid().byteSize());
            assertArrayEquals(new float[]{0.125F, 0.25F, 0.5F, 0.75F}, stream.rigid().asSlice(176, 16).toArray(JAVA_FLOAT));
            assertArrayEquals(new float[]{0, 1, 0, 1}, stream.rigid().asSlice(192 + 176, 16).toArray(JAVA_FLOAT));
            assertEquals(DrawWriter.VERTEX_SLICE, stream.draws().get(JAVA_INT, stream.drawStride() + 288));
            assertEquals(8 * 36, stream.draws().get(JAVA_LONG, stream.drawStride() + 40));
            assertEquals(8 * 36, stream.draws().get(JAVA_LONG, stream.drawStride() + 48));
        }
    }

    private void add(RigidBatch batch, int start) {
        batch.append(start, start + 8, 9, part, mesh, new Matrix4f().translation(start, 0, 0).scale(-2, 3, 1), -1, 3, 5, UvRect.FULL);
    }

    @Test
    void affineIntervalBoundsMatchAllEightTransformedCorners() {
        Matrix4f transform = new Matrix4f().translation(7, 3, -2).rotateXYZ(0.62F, -1.4F, 0.1F).scale(-3, 2, 0.5F);
        float[] local = mesh.local();
        float[] actual = new float[6];
        Bounds.transform(local, transform.get(new float[16]), actual);
        Vector3f low = new Vector3f(Float.POSITIVE_INFINITY);
        Vector3f high = new Vector3f(Float.NEGATIVE_INFINITY);
        for (int mask = 0; mask < 8; mask++) {
            Vector3f corner = new Vector3f(local[(mask & 1) == 0 ? 0 : 3], local[(mask & 2) == 0 ? 1 : 4],
                    local[(mask & 4) == 0 ? 2 : 5]).mulPosition(transform);
            low.min(corner);
            high.max(corner);
        }
        assertArrayEquals(new float[]{low.x, low.y, low.z, high.x, high.y, high.z}, actual, 0.000002F);
    }

    @Test
    void conservesQuadsAndSequenceForPureAndMixedRuns() {
        verify(new int[]{}, new int[]{0});
        verify(new int[]{0, 8, 16, 24}, new int[]{1});
        verify(new int[]{4, 12, 24}, new int[]{0, 1, 0, 1});
        verify(new int[]{0, 16}, new int[]{1, 0, 1, 0});
    }

    private void verify(int[] starts, int[] kinds) {
        var batch = new RigidBatch();
        for (int start : starts) {
            add(batch, start);
        }
        // Never convert a partial mesh.
        batch.append(28, 32, 9, part, mesh, new Matrix4f(), -1, 0, 0, UvRect.FULL);
        var history = new PoseHistory();
        history.begin(new PoseHistory.Camera(0, 0, 0, 0, 0, 0));
        try (DrawWriter writer = new DrawWriter()) {
            assertEquals(kinds.length, batch.emit(writer, surface, new Slice(10, 72, 32 * 36), new Slice(11, 4, 96), 2, 32, history));
            var geometry = writer.geometry();
            var draws = geometry.draws();
            int quads = 0;
            int instances = 0;
            for (int i = 0; i < kinds.length; i++) {
                long base = (long) i * DrawWriter.SEMANTIC_SIZE;
                assertEquals(i, draws.get(JAVA_INT, base + 284));
                assertEquals(kinds[i], draws.get(JAVA_INT, base + 288));
                assertEquals(11, draws.get(JAVA_LONG, base + 56));
                assertEquals(quads * 4, draws.get(JAVA_INT, base + 324));
                assertEquals(DrawPolicy.REACTIVE, draws.get(JAVA_INT, base + 8));
                if (kinds[i] == 0) {
                    assertEquals(72 + quads * 4 * 36, draws.get(JAVA_LONG, base + 40));
                    int slice = draws.get(JAVA_INT, base + 92) / 6;
                    assertEquals(slice * 4 * 36, draws.get(JAVA_LONG, base + 48));
                    quads += slice;
                } else {
                    assertEquals(0, draws.get(JAVA_LONG, base + 32));
                    assertEquals(instances, draws.get(JAVA_INT, base + 292));
                    int count = draws.get(JAVA_INT, base + 296);
                    float[] bounds = draws.asSlice(base + 300, 24).toArray(JAVA_FLOAT);
                    assertArrayEquals(new float[]{starts[instances] - 4, 0, 0, starts[instances + count - 1] + 2, 3, 1}, bounds);
                    quads += mesh.quads() * count;
                    instances += count;
                }
            }
            assertEquals(8, quads);
            assertEquals(starts.length, instances);
            assertEquals(starts.length * DrawWriter.RIGID_SIZE, geometry.rigid().byteSize());
        }
    }

    @Test
    void preservesAtlasIntervalsAndRejectsStableHistoryForOneReactivePart() {
        var history = new PoseHistory();
        for (int frame = 0; frame < 2; frame++) {
            history.begin(new PoseHistory.Camera(0, 0, 0, 0, 0, 0));
            var batch = new RigidBatch();
            batch.material(0, 8, 0);
            batch.material(8, 65534, 0.1F);
            batch.append(0, 8, 9, part, mesh, new Matrix4f(), -1, 0, 0, UvRect.FULL);
            batch.append(8, 16, 10, part, mesh, new Matrix4f(), -1, 0, 0, UvRect.FULL);
            batch.material(16, 7, 0);
            batch.material(20, 6, 1);
            batch.material(24, 0, 0);
            try (DrawWriter writer = new DrawWriter()) {
                assertEquals(4, batch.emit(writer, surface, new Slice(10, 0, 28 * 36), Slice.EMPTY, 0, 28, history));
                var stream = writer.geometry();
                assertEquals(8, stream.rigid().get(JAVA_INT, 4));
                assertEquals(65534, stream.rigid().get(JAVA_INT, stream.rigidStride() + 4));
                assertEquals(frame, stream.rigid().get(JAVA_INT, 20));
                assertEquals(DrawPolicy.REACTIVE, stream.draws().get(JAVA_INT, 8));
                assertEquals(7, stream.draws().get(JAVA_INT, stream.drawStride() + 28));
                assertEquals(6, stream.draws().get(JAVA_INT, 2 * stream.drawStride() + 28));
                assertEquals(0, stream.draws().get(JAVA_INT, 3 * stream.drawStride() + 28));
            }
            history.end();
        }
    }

    @Test
    void reactiveHandSlicesDoNotOverrideTheNextAtlasInterval() {
        var batch = new RigidBatch();
        batch.material(0, 3, 0.5F);
        batch.material(4, 4, 0);
        var hand = new Surface(DrawPolicy.VIEW_MODEL, surface.material(), 1, 0, 0, 0, surface.transform(), 0);
        try (var writer = new DrawWriter()) {
            assertEquals(2, batch.emit(writer, hand, new Slice(10, 0, 288), Slice.EMPTY, 0, 8, new PoseHistory()));
            var geometry = writer.geometry();
            assertEquals(DrawPolicy.REACTIVE, geometry.draws().get(JAVA_INT, 8));
            assertEquals(DrawPolicy.POST, geometry.draws().get(JAVA_INT, geometry.drawStride() + 8));
        }
    }

    @Test
    void writesCompleteHistoryOnlyAfterMatchingEveryPart() {
        var history = new PoseHistory();
        for (int frame = 0; frame < 5; frame++) {
            history.begin(new PoseHistory.Camera(2_000_000, 0, 0, 0, 0, 0));
            var batch = new RigidBatch();
            int x = frame == 4 ? 30 : frame;
            batch.append(0, 8, 9, part, mesh, new Matrix4f().translation(x, 0, 0), -1, 0, 0, UvRect.FULL);
            if (frame > 0) {
                batch.append(8, 16, 10, part, mesh, new Matrix4f(), -1, 0, 0, UvRect.FULL);
            }
            var material = new Material(0, 0, 0, frame == 3 ? DrawPolicy.GLINT : 0, 36);
            var model = new Surface(0, material, 1, 0, 0, frame == 3 ? 2 : 0, surface.transform(), 0);
            try (DrawWriter writer = new DrawWriter()) {
                int vertices = frame == 0 ? 8 : 16;
                assertEquals(1, batch.emit(writer, model, new Slice(10, 0, vertices * 36), Slice.EMPTY, 0, vertices, history));
                var geometry = writer.geometry();
                assertEquals(frame == 2 ? DrawPolicy.STABLE : DrawPolicy.REACTIVE, geometry.draws().get(JAVA_INT, 8));
                assertEquals(frame > 0 && frame < 4 ? 1 : 0, geometry.rigid().get(JAVA_INT, 20));
                assertEquals(x, geometry.rigid().get(JAVA_FLOAT, 24 + 48));
                assertEquals(frame > 0 && frame < 4 ? x - 1 : x, geometry.rigid().get(JAVA_FLOAT, 88 + 48));
            }
            history.end();
        }
    }

    @Test
    void commitsParticleLayersOnlyWhenTheWholeDrawMatches() {
        ParticleCapture particles = new ParticleCapture();
        particles.append(new float[]{1, 0, 0, 0, 0, 0, 1, 2, 0, 1, 0, 1}, new int[]{-1, 4}, 1);
        particles.append(new float[]{7, 0, 0, 0, 0, 0, 1, 1, 0, 1, 0, 1}, new int[]{-1, 8}, 1);
        var layer = new Surface(0, new Material(3, 0, 0, 0, 28), 1, 0, 0, 0, surface.transform(), 0);
        try (DrawWriter writer = new DrawWriter()) {
            assertFalse(particles.emit(writer, layer, 4));
            assertFalse(particles.emit(writer, surface, 8));
            assertEquals(0, writer.geometry().particles().byteSize());
            assertTrue(particles.emit(writer, layer, 8));
            var geometry = writer.geometry();
            assertEquals(DrawWriter.PARTICLE_INSTANCES, geometry.draws().get(JAVA_INT, 288));
            assertEquals(DrawPolicy.REACTIVE, geometry.draws().get(JAVA_INT, 8));
            assertEquals(2, geometry.draws().get(JAVA_INT, 296));
            assertArrayEquals(new float[]{-1, -2, 0, 8, 2, 0}, geometry.draws().asSlice(300, 24).toArray(JAVA_FLOAT));
            assertEquals(4, geometry.particles().get(JAVA_INT, 52));
            assertEquals(8, geometry.particles().get(JAVA_INT, DrawWriter.PARTICLE_SIZE + 52));
        }
    }

    @Test
    void computesTightRotatedParticleBounds() {
        float[] bounds = Bounds.empty();
        float z = (float) Math.sin(Math.PI / 8);
        float w = (float) Math.cos(Math.PI / 8);
        ParticleCapture.include(bounds, new float[]{10, 5, -4, 0, 0, z, w, 2}, 0);
        float extent = (float) Math.sqrt(8);
        assertArrayEquals(new float[]{10 - extent, 5 - extent, -4, 10 + extent, 5 + extent, -4}, bounds, 1e-6F);
    }
}
