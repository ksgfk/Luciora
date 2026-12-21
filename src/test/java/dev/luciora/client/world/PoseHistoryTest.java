package dev.luciora.client.world;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertNotEquals;
import static org.junit.jupiter.api.Assertions.assertNull;

import java.util.List;
import java.util.Map;

import dev.luciora.client.world.PoseHistory.Camera;
import net.minecraft.client.model.geom.ModelPart;
import org.joml.Matrix4f;
import org.junit.jupiter.api.Test;

final class PoseHistoryTest {
    private final PoseHistory history = new PoseHistory();
    private final ModelPart part = new ModelPart(List.of(), Map.of());
    private final Camera origin = new Camera(0, 0, 0, 0, 0, 0);

    private float[] pose(float x) {
        return new Matrix4f().translation(x, 0, 0).get(new float[16]);
    }

    @Test
    void growsThroughHashCollisionsAndRetiresConsumedAndSkippedOwners() {
        for (int frame = 0; frame < 5; frame++) {
            history.begin(origin);
            for (int i = 1; i <= 400; i++) {
                long key = ((long) i << 32) | i;
                if (frame == 2 && i % 2 == 0) {
                    continue;
                }
                for (int j = 0; j < 3; j++) {
                    float[] current = pose(i + j);
                    float[] old = history.record(key, part, current);
                    if (frame == 0 || frame == 3 && i % 2 == 0) {
                        assertNull(old);
                    } else {
                        assertArrayEquals(current, old);
                    }
                }
            }
            history.end();
        }
    }

    @Test
    void rebasesTheLastRenderedPoseAcrossBlocksAndViewRotations() {
        for (int i = 0; i < 50; i++) {
            Camera camera = new Camera(2_000_000 + i / 3, 78 + i % 2, -2_000_000 - i / 6,
                    i % 3 * 0.317, i % 5 * 0.1, i % 6 * 0.16);
            history.begin(camera);
            Matrix4f view = new Matrix4f().rotationXYZ(0.17F * i, -0.29F * i, 0);
            Matrix4f local = new Matrix4f().translation((float) (2_000_006.2 - camera.x() - camera.dx()),
                    (float) (78.9 - camera.y() - camera.dy()), (float) (-2_000_004.1 - camera.z() - camera.dz())).rotateY(0.2F);
            float[] modelView = new Matrix4f(view).mul(local).get(new float[16]);
            float[] current = new float[16];
            Transforms.relative(view.invert(), modelView, current);
            float[] previous = history.record(3, part, current);
            if (i == 0) {
                assertNull(previous);
            } else {
                assertArrayEquals(current, previous, 0.0000099F);
            }
            history.end();
        }
    }

    @Test
    void separatesOwnersPartsAndOccurrencesAndDropsMissedFrames() {
        var other = new ModelPart(List.of(), Map.of());
        long entity = ModelCapture.entityKey(0);
        long block = ModelCapture.blockKey(0);
        assertNotEquals(entity, block);
        history.begin(origin);
        assertNull(history.record(entity, part, pose(1)));
        assertNull(history.record(entity, part, pose(2)));
        assertNull(history.record(entity, other, pose(3)));
        assertNull(history.record(block, part, pose(4)));
        history.end();
        history.begin(origin);
        assertArrayEquals(pose(4), history.record(block, part, pose(5)));
        assertArrayEquals(pose(3), history.record(entity, other, pose(6)));
        assertArrayEquals(pose(1), history.record(entity, part, pose(7)));
        assertArrayEquals(pose(2), history.record(entity, part, pose(8)));
        assertNull(history.record(entity, part, pose(9)));
        history.end();
        history.begin(origin);
        assertNull(history.record(entity, part, pose(24)));
        history.end();
        history.begin(origin);
        assertNull(history.record(block, part, pose(5)));
        assertArrayEquals(pose(24), history.record(entity, part, pose(25)));
        history.end();
        history.reset();
        history.begin(origin);
        assertNull(history.record(entity, part, pose(25)));
        history.end();
    }
}
