package dev.luciora.client.world;

import static org.junit.jupiter.api.Assertions.assertArrayEquals;
import static org.junit.jupiter.api.Assertions.assertEquals;
import static org.junit.jupiter.api.Assertions.assertFalse;
import static org.junit.jupiter.api.Assertions.assertTrue;

import dev.luciora.client.world.DrawPolicy.Scope;
import org.joml.Matrix4f;
import org.junit.jupiter.api.Test;

final class DrawPolicyTest {
    @Test
    void separatesUiHandAndNestedTerrain() {
        DrawPolicy policy = new DrawPolicy();
        assertEquals(DrawPolicy.GUI, policy.current().domain(false));
        assertFalse(policy.accepts(0, true, false));
        policy.push(Scope.WORLD);
        assertEquals(DrawPolicy.LIT, policy.current().domain(true));
        assertEquals(DrawPolicy.VFX, policy.current().domain(false));
        assertEquals(DrawPolicy.REACTIVE, policy.current().temporal(0));
        policy.push(Scope.TERRAIN);
        assertFalse(policy.accepts(1, true, false));
        assertTrue(policy.accepts(1, false, false, true));
        assertEquals(DrawPolicy.VFX, policy.current().domain(false));
        policy.pop();
        assertEquals(Scope.WORLD, policy.current());
        for (Scope scope : new Scope[]{Scope.OUTLINE, Scope.SEE_THROUGH, Scope.ALWAYS_ON_TOP}) {
            assertEquals(DrawPolicy.UI, scope.domain(true));
            assertEquals(scope == Scope.OUTLINE ? DrawPolicy.REACTIVE : DrawPolicy.POST, scope.temporal(0));
        }
        policy.pop();
        policy.push(Scope.HAND);
        assertEquals(DrawPolicy.VIEW_MODEL, policy.current().domain(true));
        assertEquals(DrawPolicy.POST, policy.current().temporal(0));
        assertEquals(DrawPolicy.REACTIVE, policy.current().temporal(DrawPolicy.GLINT));
        policy.pop();
        assertEquals(Scope.SCREEN, policy.current());
    }

    @Test
    void onlyCustomInputAttachmentsRetainLaterSubpasses() {
        DrawPolicy policy = new DrawPolicy();
        policy.push(Scope.WORLD);
        for (int stage = 1; stage <= 3; stage++) {
            assertEquals(stage == 1, policy.accepts(stage, true, true));
            assertEquals(stage == 1, policy.accepts(stage, false, false));
            assertTrue(policy.accepts(stage, false, true));
        }
    }

    @Test
    void stripsPitchAndYawFromBlockEntityIncludingLocalOffset() {
        Matrix4f model = new Matrix4f().translation(14, -7, 2).rotateY(0.75F);
        float[] expected = new Matrix4f(model).translate(0.2F, 0, -0.3F).get(new float[16]);
        for (float yaw : new float[]{-2.4F, 0, 1.2F}) {
            for (float pitch : new float[]{-1, 0.2F, 1.3F}) {
                Matrix4f view = new Matrix4f().rotationXYZ(pitch, yaw, 0.1F);
                float[] input = new Matrix4f(view).mul(model).translate(0.2F, 0, -0.3F).get(new float[16]);
                float[] result = new float[16];
                Transforms.relative(view.invert(), input, result);
                assertArrayEquals(expected, result, 0.00001F);
            }
        }
    }

    @Test
    void checksNestedShaderImportsAgainstTheReloadSource() {
        ShaderOrigins origins = new ShaderOrigins();
        String root = "minecraft:shaders/core/entity.fsh";
        String child = "minecraft:shaders/include/light.glsl";
        origins.record(root, "vanilla", "#include <minecraft:fog.glsl>");
        origins.record("minecraft:shaders/include/fog.glsl", "vanilla", "#moj_import <light.glsl>");
        assertFalse(origins.vanilla(root));
        origins.record(child, "vanilla", "");
        assertTrue(origins.vanilla(root));
        origins.record(child, "pack", "");
        assertFalse(origins.vanilla(root));
        origins.record(root, "pack", "");
        assertFalse(origins.vanilla(root));
    }
}
