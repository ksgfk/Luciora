package dev.luciora.client.world;

import static java.lang.foreign.ValueLayout.JAVA_INT;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertTrue;

import dev.luciora.bridge.NativeRenderer;
import net.minecraft.client.resources.palette.PalettedTextureManager;
import net.minecraft.resources.Identifier;
import net.minecraft.world.phys.Vec3;
import org.junit.jupiter.api.AfterEach;
import org.joml.Matrix4f;
import org.junit.jupiter.api.Test;

class PartMotionTest {
    private final Object world = new Object();

    @AfterEach
    void reset() {
        PartMotion.frame(null, false, null, null);
    }

    private static int[] record(Object owner, Object shape, int translation) {
        return record(owner, shape, translation, 1);
    }

    private static int[] record(Object owner, Object shape, int translation, float axis) {
        Object submit = new Object();
        PartMotion.push(owner);
        PartMotion.submit(submit);
        PartMotion.pop();
        PartMotion.prepare(submit, null);
        int[] instance = new int[20];
        instance[3] = translation;
        instance[0] = Float.floatToRawIntBits(axis);
        PartMotion.capture(instance, 0, shape);
        return instance;
    }

    @Test
    void previousPoseFollowsSubjectAndMeshAcrossReorderedDraws() {
        assertEquals(240, NativeRenderer.WORLD_FRAME_BYTES);
        assertEquals(64, NativeRenderer.WORLD_PART_BYTES);
        PartMotion.frame(world, true, null, Vec3.ZERO);
        for (int i = 0; i < 410; ++i) assertEquals(0, record(i, 1, 101 + i)[19]);
        record(13L, 1, 12);
        record(13, 2, 77);
        PartMotion.frame(world, true, null, Vec3.ZERO);
        assertEquals(1, record(13, 2, 88)[19]);
        assertEquals(2, record(13L, 1, 32)[18]);
        assertEquals(1, record(13, 1, 53)[19]);
        assertEquals(1, record(409, 1, 44)[19]);
        PartMotion.finish();
        var snapshot = PartMotion.snapshot();
        assertTrue(snapshot.isReadOnly());
        assertEquals(256, snapshot.byteSize());
        assertEquals(77, snapshot.get(JAVA_INT, 12));
        assertEquals(12, snapshot.get(JAVA_INT, 76));
        assertEquals(114, snapshot.get(JAVA_INT, 140));
        assertEquals(510, snapshot.get(JAVA_INT, 204));
    }

    @Test
    void layerAndTrimFollowDeferredSubmissionWithoutTemporalHistory() {
        PartMotion.frame(world, false, null, Vec3.ZERO);
        var submission = new Object();
        PartMotion.equipment("netherite", "trims/color_palettes/gold");
        PartMotion.submit(submission);
        PartMotion.endEquipment();
        PartMotion.prepare(submission, null);
        int[] armor = new int[20];
        PartMotion.capture(armor, 0, 4);
        assertEquals(21 << 2, armor[19]);
        assertEquals(0, PartMotion.snapshot().byteSize());
        PartMotion.prepare(submission, new PalettedTextureManager.Handle() {
            public Identifier textureLocation() {return Identifier.withDefaultNamespace("test");}
            public float getU(float t) {return .5f + .25f * t;}
            public float getV(float t) {return .125f + .5f * t;}
        });
        int[] trim = new int[20];
        PartMotion.capture(trim, 0, 4);
        assertEquals(4 << 2 | 2, trim[19]);
        assertEquals(1, trim[18]);
        assertEquals(Float.floatToRawIntBits(.5f), PartMotion.snapshot().get(JAVA_INT, 48));
        assertEquals(Float.floatToRawIntBits(.25f), PartMotion.snapshot().get(JAVA_INT, 56));
        assertEquals(0, record(3, 4, 20)[19]);
    }

    @Test
    void repeatedPartsFollowWorldTransformsAtTheBorderAndNeverShareAPose() {
        var shape = new Object();
        var eye = new Vec3(29999980.875, 180.5, -29999995.25);
        PartMotion.frame(world, true, null, eye);
        for (int i = 0; i < 4; ++i) record(19, shape, Float.floatToIntBits(i * .25f + .125f));
        PartMotion.frame(world, true, null, eye.add(2.75, 0, 0));
        int[] order = {2, 0, 3, 1};
        for (int i : order)
            assertEquals(1, record(19, shape, Float.floatToIntBits(i * .25f + .125f - 2.75f + .025f))[19]);
        assertEquals(0, record(19, shape, 0)[19]);
        for (int i = 0; i < order.length; i++)
            assertEquals(Float.floatToIntBits(order[i] * .25f + .125f),
                    PartMotion.snapshot().get(JAVA_INT, (long)i * NativeRenderer.WORLD_PART_BYTES + 12));
    }

    @Test
    void identicalOriginsUseBasisAndRebuiltMeshesStartUntracked() {
        var shape = new Object();
        PartMotion.frame(world, true, null, Vec3.ZERO);
        record(12, shape, 0, 1);
        record(12, shape, 0, -1);
        PartMotion.frame(world, true, null, Vec3.ZERO);
        assertEquals(0, record(12, new Object(), 0)[19]);
        assertEquals(1, record(12, shape, 0, .88f)[19]);
        assertEquals(1, record(12, shape, 0, -.88f)[19]);
        assertEquals(Float.floatToIntBits(1), PartMotion.snapshot().get(JAVA_INT, NativeRenderer.WORLD_PART_BYTES));
        assertEquals(Float.floatToIntBits(-1), PartMotion.snapshot().get(JAVA_INT, NativeRenderer.WORLD_PART_BYTES * 2));
        assertEquals(0, record(12, shape, 0)[19]);
    }

    @Test
    void sparsePoseStorageCanGrowPastUntrackedSubmissions() {
        var shape = new Object();
        PartMotion.frame(world, true, null, Vec3.ZERO);
        for (int i = 0; i < 1025; ++i) record(null, shape, i);
        record(1, shape, 58);
        PartMotion.frame(world, true, null, Vec3.ZERO);
        assertEquals(1, record(1, shape, 17)[19]);
        assertEquals(58, PartMotion.snapshot().get(JAVA_INT, 12));
    }

    @Test
    void noHistoryAfterAbsenceOrWorldChange() {
        PartMotion.frame(world, true, null, Vec3.ZERO);
        record(42, 3, 64);
        PartMotion.frame(world, true, null, Vec3.ZERO);
        PartMotion.frame(world, true, null, Vec3.ZERO);
        assertEquals(0, record(42, 3, 74)[19]);
        assertEquals(74, PartMotion.snapshot().get(JAVA_INT, 12));
        PartMotion.frame(new Object(), true, null, Vec3.ZERO);
        assertEquals(0, record(42, 3, 84)[19]);
    }

    @Test
    void handLightsUseAnimatedPosesEvenWithoutTemporalHistory() {
        float[] values = new float[2];
        PartMotion.frame(world, false, (id, left, pose) -> values[left ? 0 : 1] = id + pose.m30(), Vec3.ZERO);
        PartMotion.push(17);
        var pose = new Matrix4f().translation(.125f, 2, -3);
        PartMotion.itemPosition(true, pose);
        PartMotion.push(37L);
        PartMotion.itemPosition(true, pose);
        PartMotion.pop();
        PartMotion.itemPosition(false, pose.translation(-.25f, 2, -3));
        PartMotion.pop();
        PartMotion.finish();
        PartMotion.push(21);
        PartMotion.itemPosition(false, pose);
        PartMotion.pop();
        assertEquals(17.125f, values[0]);
        assertEquals(16.75f, values[1]);
    }
}
