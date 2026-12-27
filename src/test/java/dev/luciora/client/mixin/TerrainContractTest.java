package dev.luciora.client.mixin;

import static org.junit.jupiter.api.Assertions.assertTrue;

import java.io.IOException;
import java.lang.reflect.Field;
import java.util.ArrayList;
import java.util.Set;

import org.junit.jupiter.api.Test;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.tree.ClassNode;
import org.objectweb.asm.tree.InsnNode;
import org.objectweb.asm.tree.LabelNode;
import org.objectweb.asm.tree.MethodInsnNode;
import org.objectweb.asm.tree.MethodNode;

class TerrainContractTest {
    private static ClassNode level() {
        var node = new ClassNode();
        node.name = "LevelRenderer";
        for (String name : new String[]{"compileSections", "renderLevel"}) {
            var method = new MethodNode(Opcodes.ACC_PUBLIC, name, "()V", null, null);
            method.instructions.add(new InsnNode(Opcodes.RETURN));
            node.methods.add(method);
        }
        return node;
    }

    @Test
    void unrelatedEventsAndDebugLabelsLeaveCoreIntact() throws IOException, ClassNotFoundException {
        var actual = level();
        actual.methods.getFirst().instructions.insert(new LabelNode());
        actual.methods.getLast().instructions.insert(new MethodInsnNode(Opcodes.INVOKESTATIC, "Observer", "sky", "()V"));
        var rejected = new ArrayList<String>();
        TerrainContract.verifyLevel(level(), actual, rejected::add);
        assertTrue(rejected.isEmpty(), rejected.toString());
    }

    @Test
    void localLookingHandlerCannotImpersonateTheOriginal() throws IOException, ClassNotFoundException {
        var actual = level();
        actual.methods.getFirst().instructions.insert(new MethodInsnNode(Opcodes.INVOKESTATIC, actual.name, "handler$luciora$fake", "()V"));
        actual.methods.add(new MethodNode(Opcodes.ACC_STATIC, "handler$luciora$fake", "()V", null, null));
        var rejected = new ArrayList<String>();
        TerrainContract.verifyLevel(level(), actual, rejected::add);
        assertTrue(rejected.contains("LevelRenderer.compileSections modified by handler$luciora$fake"));
    }

    @Test
    void coreBodyChangesWithoutHandlersAreVisible() throws IOException, ClassNotFoundException {
        var actual = level();
        actual.methods.getFirst().instructions.insert(new InsnNode(Opcodes.NOP));
        var rejected = new ArrayList<String>();
        TerrainContract.verifyLevel(level(), actual, rejected::add);
        assertTrue(rejected.contains("LevelRenderer.compileSections instruction mismatch"));
    }

    @Test
    void untrackedVertexWriterDisablesElision() {
        var builder = new ClassNode();
        builder.name = "Builder";
        builder.methods.add(new MethodNode(Opcodes.ACC_PRIVATE, "addQuad", "(LQuad;FFFIIJ)V", null, null));
        var rejected = new ArrayList<String>();
        TerrainContract.verifyBuilder(new ClassNode(), builder, false, rejected::add);
        assertTrue(rejected.getFirst().contains("untracked face writer"));
    }

    @Test
    void dispatchWatchListIncludesDrawIndirectAndDrawSeparate() throws Exception {
        Field dispatchField = TerrainPlugin.class.getDeclaredField("DISPATCH");
        dispatchField.setAccessible(true);
        @SuppressWarnings("unchecked")
        Set<String> dispatch = (Set<String>) dispatchField.get(null);
        assertTrue(dispatch.contains("ChunkSectionsToRender"));
        assertTrue(dispatch.contains("ChunkSectionsToRender$DrawIndirect"));
        assertTrue(dispatch.contains("ChunkSectionsToRender$DrawSeparate"));
    }
}
