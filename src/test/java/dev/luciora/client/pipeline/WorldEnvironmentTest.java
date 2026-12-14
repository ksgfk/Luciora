package dev.luciora.client.pipeline;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertTrue;

import dev.luciora.bridge.NativeRenderer;
import dev.luciora.client.terrain.AtlasOptics;
import it.unimi.dsi.fastutil.longs.LongOpenHashSet;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayList;
import java.util.BitSet;
import java.util.List;
import java.util.UUID;
import net.minecraft.core.Direction;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.phys.Vec3;
import org.joml.Matrix4f;
import org.joml.Vector3f;
import org.junit.jupiter.api.Test;

class WorldEnvironmentTest {
    @Test
    void burnerAperturesRotateWithTheirBlockFace() {
        var opening = new AtlasOptics.Aperture(.75f, .875f, .2f);
        for (var face : Direction.Plane.HORIZONTAL) {
            var source = BlockEmitters.burner(4, 2, 15, face, 13, opening);
            int dx = face.getStepX(), dz = face.getStepZ();
            double x = source.x() - 4.5, z = source.z() - 15.5;
            assertEquals(.5, dx * x + dz * z);
            assertEquals(.25, dz * x - dx * z);
            assertEquals(2.125f, source.y());
            assertEquals(.2f, source.aperture());
            assertEquals(13, source.level());
            int encoded = (source.flags() & LavaFaces.DISK) >>> 7;
            assertEquals(dx != 0 ? dx > 0 ? 1 : 2 : dz > 0 ? 5 : 6, encoded);
        }
        var fallback = BlockEmitters.burner(0, 0, 0, Direction.SOUTH, 13, null);
        assertEquals(1, Math.PI * fallback.aperture() * fallback.aperture(), 1e-6);
    }

    @Test
    void viewModelGripRotatesWithTheCameraAndMirrorsAcrossHands() {
        var left = new Vector3f(1, 0, 0);
        var up = new Vector3f(0, 1, 0);
        var ahead = new Vector3f(0, 0, 1);
        for (int side : new int[]{1, -1}) {
            var grip = new Matrix4f().translation(side * .56f, -.52f, -.72f);
            Vec3 flat = LocalLights.heldOffset(grip, left, up, ahead);
            assertEquals(-side * .28, flat.x, 1e-6);
            assertEquals(-.26, flat.y, 1e-6);
            assertEquals(.36, flat.z, 1e-6);
            Vec3 down = LocalLights.heldOffset(grip, left, ahead, new Vector3f(0, -1, 0));
            assertEquals(flat.length(), down.length(), 1e-6);
            assertEquals(-flat.z, down.y);
            assertEquals(flat.y, down.z);
        }
    }

    @Test
    void torchesEmitAtTheParticleOriginTowardsTheSupportingWall() {
        var floor = BlockEmitters.torch(1, 5, 13, 0, 14, 0, Direction.UP);
        assertEquals(5.70f, floor.y());
        assertEquals(1.5f, floor.x());
        assertEquals(13.5f, floor.z());
        for (var facing : Direction.Plane.HORIZONTAL) {
            var wall = BlockEmitters.torch(1, 5, 13, 0, 14, 0, facing);
            assertEquals(5.92f, wall.y());
            assertEquals(1.5f - .27f * facing.getStepX(), wall.x());
            assertEquals(13.5f - .27f * facing.getStepZ(), wall.z());
        }
    }

    @Test
    void candleOffsetsShareIntensityAndRetainTheRangeOfTheBlock() {
        var offsets = List.of(new Vec3(.375, .5, .5), new Vec3(.625, .375, .5),
                              new Vec3(.5, .4375, .375), new Vec3(.5, .5625, .625));
        for (int count = 1; count <= 4; ++count) {
            var group = new BlockEmitters.Source(15.5f, .5f, 8.5f, 1850, 3 * count, BlockEmitters.FLAME);
            var wicks = new ArrayList<BlockEmitters.Source>();
            BlockEmitters.candles(wicks, group, count, offsets.subList(0, count));
            assertEquals(count, wicks.size());
            var phases = new BitSet();
            double total = 0;
            for (int i = 0; i < count; ++i) {
                var wick = wicks.get(i);
                phases.set(LocalLights.wickSeed(17, wick));
                assertEquals(group.level(), wick.level());
                assertEquals(group.tint(), wick.tint());
                assertEquals(15 + offsets.get(i).x, wick.x());
                assertEquals(offsets.get(i).y, wick.y());
                assertEquals(8 + offsets.get(i).z, wick.z());
                total += wick.share();
            }
            assertEquals(1, total, 1e-6);
            assertEquals(count, phases.cardinality());
        }
    }

    @Test
    void cameraZoomTracksImmersionAndTheSelectedFovEffect() {
        float scale = 60f / 70f;
        assertEquals(1f, WaterState.immersedFov(-.01f, scale));
        assertEquals(1f, WaterState.immersedFov(0, scale));
        assertEquals(1f, WaterState.immersedFov(.001f, scale), .0001f);
        assertEquals(65f, 70f * WaterState.immersedFov(.0375f, scale), .001f);
        assertEquals(scale, WaterState.immersedFov(.075f, scale));
        assertEquals(scale, WaterState.immersedFov(16, scale));
        assertEquals(1f, WaterState.immersedFov(16, 1));
    }

    @Test
    void flamePhaseIsLockedToTheBlockOnBothSidesOfZeroAndFarFromTheOrigin() {
        var phases = new BitSet();
        for (int origin : new int[]{0, 29999980, -29999980}) {
            phases.clear();
            for (int i = 0; i < 8; ++i) {
                int x = origin - (i & 1), y = -((i >> 1) & 1), z = origin - (i >> 2);
                int seed = LocalLights.flameSeed(x + .5, y + .5, z + .5);
                assertEquals(seed, LocalLights.flameSeed(x + .001, y + .9, z + .999));
                phases.set(seed);
            }
            assertEquals(8, phases.cardinality());
        }
    }

    @Test
    void flameSeedsFollowTheEntityAndThePhysicalHand() {
        var seeds = new BitSet();
        var owner = new UUID(1, 2);
        for (int slot = 0; slot <= 2; ++slot) {
            int seed = LocalLights.flameSeed(owner, slot);
            assertEquals(seed, LocalLights.flameSeed(UUID.fromString(owner.toString()), slot));
            seeds.set(seed);
        }
        seeds.set(LocalLights.flameSeed(new UUID(2, 1), 0));
        assertEquals(4, seeds.cardinality());
    }

    @Test
    void lightingUpdatesAreClippedAndSortedAtTheWorldBorder() {
        var window = new LocalLights.Window(-1875000, 1874935, 65);
        var updates = new LongOpenHashSet();
        updates.add(ChunkPos.pack(-1874936, 1874999));
        updates.add(ChunkPos.pack(-1874935, 1874934));
        updates.add(ChunkPos.pack(-1875000, 1874935));
        updates.add(ChunkPos.pack(-1875001, 1874935));
        updates.add(ChunkPos.pack(-1874936, 1874935));
        var dirty = new BitSet();
        dirty.set(64);
        window.mark(updates, dirty);
        assertEquals(5, updates.size());
        assertEquals(3, dirty.cardinality());
        assertEquals(0, dirty.nextSetBit(0));
        assertEquals(64, dirty.nextSetBit(1));
        assertEquals(65 * 65 - 1, dirty.nextSetBit(65));
        assertEquals(-1, window.index(-1874935, 1874935));
        assertEquals(-1, window.index(-1875000, 1875000));
    }

    @Test
    void rebasingStaticLightsPreservesAttributesAndDiscardsLastFramesDynamicTail() {
        int stride = NativeRenderer.WORLD_LIGHT_BYTES;
        var lights = new LocalLights.StaticLights();
        var data = ByteBuffer.allocate(1030 * stride).order(ByteOrder.LITTLE_ENDIAN);
        double x = -29999980.25, z = 29999980.875;
        for (int i = 0; i < 1025; ++i) {
            lights.add(x + i, .375, z - i);
            for (int j = 12; j < stride; j += 4) data.putInt(i * stride + j, 31 * i + j);
        }
        for (double d : new double[]{0, .03125, .999, -.125}) {
            data.clear();
            var eye = new Vec3(x - d, 2.5, z + d);
            lights.rebase(data, eye);
            assertEquals(1025 * stride, data.position());
            for (int i = 0; i < 1025; ++i) {
                assertEquals((float)(x + i - eye.x), data.getFloat(i * stride));
                assertEquals(-2.125f, data.getFloat(i * stride + 4));
                assertEquals((float)(z - i - eye.z), data.getFloat(i * stride + 8));
                for (int j = 12; j < stride; j += 4) assertEquals(31 * i + j, data.getInt(i * stride + j));
            }
            data.putFloat(77);
        }
        lights.reset();
        lights.rebase(data, Vec3.ZERO);
        assertEquals(0, data.position());
        lights.add(.5, 2, -.25);
        lights.rebase(data, Vec3.ZERO);
        assertEquals(stride, data.position());
        assertEquals(-.25f, data.getFloat(8));
    }

    @Test
    void flashRotationPreservesCelestialAnglesAfterTheFixedWakeArray() {
        ByteBuffer data = ByteBuffer.allocate(624);
        data.position(432);
        new WaterState().write(data, null);
        assertEquals(608, data.position());
        WorldEnvironment.endFlash(data, -30, 90, .75f);
        assertEquals(624, data.position());
        assertEquals(-Math.sqrt(.75), data.getFloat(608), 1e-6);
        assertEquals(.5, data.getFloat(612), 1e-6);
        assertEquals(0, data.getFloat(616), 1e-6);
        assertEquals(.75f, data.getFloat(620));
    }

    @Test
    void biomeWeightsFormAPartitionOfUnityAcrossNegativeCoordinates() {
        for (int i = -512; i <= 512; ++i) {
            double x = i / 128.0;
            int center = (int)Math.round(x);
            float sum = 0;
            for (int p = center - 1; p <= center + 1; ++p) {
                float weight = WorldEnvironment.weight(x - p);
                assertTrue(weight >= 0 && weight <= 1);
                sum += weight;
            }
            assertEquals(1, sum, 1e-6);
        }
    }

    @Test
    void movingTheSamplingWindowDoesNotIntroduceAColorStep() {
        assertEquals(0, WorldEnvironment.weight(1.5));
        assertEquals(0, WorldEnvironment.weight(-1.5));
        assertEquals(0.75f, WorldEnvironment.weight(0));
        assertEquals(WorldEnvironment.weight(0.5 - 1e-6), WorldEnvironment.weight(0.5 + 1e-6), 3e-6);
        assertEquals(WorldEnvironment.weight(-0.5), WorldEnvironment.weight(0.5));
    }
}
