package dev.luciora.client.pipeline;

import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertTrue;

import dev.luciora.bridge.NativeRenderer;
import java.nio.ByteOrder;
import net.minecraft.world.phys.Vec3;
import org.junit.jupiter.api.Test;

class GuardianAttackTest {
    @Test
    void equalLengthSegmentsConservePowerAndCarryTheChargedSpectrum() {
        var lights = new LocalLights();
        lights.attack(Vec3.ZERO, Vec3.ZERO, 1);
        lights.attack(Vec3.ZERO, new Vec3(1, 0, 0), 0);
        assertEquals(0, lights.snapshot().byteSize());
        lights.attack(new Vec3(-6, 1, 2), new Vec3(6, 1, 2), 1);
        var bytes = lights.snapshot().asByteBuffer().order(ByteOrder.LITTLE_ENDIAN);
        assertEquals(2 * NativeRenderer.WORLD_LIGHT_BYTES, bytes.remaining());
        for (int i = 0; i < 2; ++i) {
            assertEquals(i == 0 ? -3f : 3f, bytes.getFloat());
            assertEquals(1f, bytes.getFloat());
            assertEquals(2f, bytes.getFloat());
            assertEquals(13f, bytes.getFloat());
            assertEquals(0xffbc00, bytes.getInt());
            assertEquals(.9f, bytes.getFloat(), 1e-6f);
            assertEquals(1 | 32 | NativeRenderer.WORLD_LIGHT_ORIENTED | (511 << 12), bytes.getInt());
            assertEquals(3f, bytes.getFloat());
        }
    }

    @Test
    void foldHandlesNegativeDepthAndSignedAxes() {
        for (var axis : new Vec3[]{new Vec3(0, 0, -1), new Vec3(0, 0, 1), new Vec3(-1, -1, 2),
                new Vec3(1, -4, -2), new Vec3(-3, 2, -4), new Vec3(-1, 0, 0)}) {
            var lights = new LocalLights();
            lights.attack(Vec3.ZERO, axis, .25f);
            var bytes = lights.snapshot().asByteBuffer().order(ByteOrder.LITTLE_ENDIAN);
            int tint = bytes.getInt(16);
            assertTrue((tint & 255) > (tint >> 16));
            int flags = bytes.getInt(24);
            double x = (flags << 10 >> 22) / 511., y = (flags >> 22) / 511.;
            double z = 1 - Math.abs(x) - Math.abs(y);
            double correction = Math.max(-z, 0);
            var decoded = new Vec3(x - Math.copySign(correction, x), y - Math.copySign(correction, y), z);
            assertTrue(decoded.normalize().distanceTo(axis.normalize()) < .005);
        }
    }
}
