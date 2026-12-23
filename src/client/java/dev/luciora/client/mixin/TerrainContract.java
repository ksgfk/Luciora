package dev.luciora.client.mixin;

import java.io.IOException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.function.Consumer;

import dev.luciora.client.terrain.TerrainGate;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.tree.AbstractInsnNode;
import org.objectweb.asm.tree.ClassNode;
import org.objectweb.asm.tree.FieldInsnNode;
import org.objectweb.asm.tree.InvokeDynamicInsnNode;
import org.objectweb.asm.tree.LabelNode;
import org.objectweb.asm.tree.LdcInsnNode;
import org.objectweb.asm.tree.MethodInsnNode;
import org.objectweb.asm.tree.MethodNode;
import org.objectweb.asm.tree.TypeInsnNode;
import org.objectweb.asm.tree.VarInsnNode;
import org.spongepowered.asm.mixin.Mixins;
import org.spongepowered.asm.mixin.transformer.meta.MixinMerged;
import org.spongepowered.asm.service.MixinService;
import org.spongepowered.asm.util.Annotations;

/** MixinExtras can finish wrapping after postApply. Inspect the completed nodes before the first upload epoch. */
final class TerrainContract {
    private static final String LEVEL = "net.minecraft.client.renderer.LevelRenderer";
    private static final String COMPILER = "net.minecraft.client.renderer.chunk.SectionCompiler";
    private static final String BUILDER = "com.mojang.blaze3d.vertex.SectionBufferBuilder";
    private static final String SECTIONS = "net/minecraft/client/renderer/chunk/ChunkSectionsToRender";
    private static final String CALLBACK = "org/spongepowered/asm/mixin/injection/callback/CallbackInfoReturnable";
    private static final Set<String> CORE = Set.of("extractSectionDrawGroups", "prepareChunkRenders",
            "prepareChunkRendersIndirect", "renderSectionLayer", "compileSections", "clearVisibleSections");

    private ClassNode original;
    private final Map<String, ClassNode> builders = new HashMap<>();
    private final Set<String> dispatch = new HashSet<>();
    private final Map<String, ClassNode> merged = new HashMap<>();

    void capture(Map<String, ClassNode> nodes) {
        original = nodes.get(LEVEL);
        builders.put(COMPILER, nodes.get(COMPILER));
        builders.put(BUILDER, nodes.get(BUILDER));
        for (var name : CORE) {
            // 26.4 moved layer execution to ChunkSectionsToRender, an exclusive dispatcher target.
            if (!name.equals("renderSectionLayer") && original.methods.stream().noneMatch(m -> m.name.equals(name))) {
                throw new IllegalStateException(LEVEL + "." + name);
            }
        }
    }

    void rejectDispatch(String target) {
        dispatch.add(target);
        TerrainGate.veto("external mixin -> " + target);
    }

    void inspect(String target, ClassNode node) {
        if (target.equals(LEVEL) || builders.containsKey(target) || dispatch.contains(target)) {
            merged.put(target, node);
        }
    }

    void verify() {
        try {
            for (String name : List.of(LEVEL, COMPILER, BUILDER)) {
                Class.forName(name, false, getClass().getClassLoader());
                var node = merged.get(name);
                if (node == null) {
                    TerrainGate.veto(name + " merge unavailable");
                } else if (name.equals(LEVEL)) {
                    verifyLevel(original, node, TerrainGate::veto);
                } else {
                    verifyBuilder(builders.get(name), node, name.equals(COMPILER), TerrainGate::veto);
                }
            }
            for (String target : dispatch) {
                Class.forName(target, false, getClass().getClassLoader());
                var node = merged.get(target);
                if (node != null) {
                    for (var method : node.methods) {
                        if (!local(method) && !owner(method).isEmpty()) {
                            TerrainGate.veto(owner(method) + " -> " + target + "." + method.name);
                        }
                    }
                }
            }
        } catch (ReflectiveOperationException | IOException | RuntimeException | LinkageError failure) {
            TerrainGate.veto("Terrain bytecode unavailable " + failure);
        } finally {
            merged.clear();
            builders.clear();
            original = null;
        }
    }

    private static MethodNode method(ClassNode node, String name, String desc) {
        return node.methods.stream().filter(m -> m.name.equals(name) && m.desc.equals(desc)).findFirst().orElse(null);
    }

    private static String owner(MethodNode method) {
        var annotation = Annotations.getVisible(method, MixinMerged.class);
        return annotation == null ? "" : Annotations.getValue(annotation, "mixin", "");
    }

    private static boolean local(MethodNode method) {
        return owner(method).startsWith("dev.luciora.client.mixin.");
    }

    private static List<AbstractInsnNode> code(MethodNode method) {
        var result = new ArrayList<AbstractInsnNode>();
        for (var instruction : method.instructions) {
            if (instruction.getOpcode() >= 0) {
                result.add(instruction);
            }
        }
        return result;
    }

    private static boolean matches(List<AbstractInsnNode> code, int start, int... opcodes) {
        if (start < 0 || start + opcodes.length > code.size()) {
            return false;
        }
        for (int i = 0; i < opcodes.length; i++) {
            if (code.get(start + i).getOpcode() != opcodes[i]) {
                return false;
            }
        }
        return true;
    }

    // Only a non-cancellable tail callback publishing the original result through a trivial final-class setter.
    private static boolean publication(MethodNode handler, List<AbstractInsnNode> body, int i)
            throws ClassNotFoundException, IOException {
        if (!matches(body, i - 11, Opcodes.DUP, Opcodes.ASTORE, Opcodes.NEW, Opcodes.DUP, Opcodes.LDC,
                Opcodes.ICONST_0, Opcodes.ALOAD, Opcodes.INVOKESPECIAL, Opcodes.ASTORE,
                Opcodes.ALOAD, Opcodes.ALOAD, Opcodes.INVOKEVIRTUAL, Opcodes.ARETURN)
                || !((TypeInsnNode) body.get(i - 9)).desc.equals(CALLBACK)
                || ((VarInsnNode) body.get(i - 10)).var != ((VarInsnNode) body.get(i - 5)).var
                || ((VarInsnNode) body.get(i - 3)).var != ((VarInsnNode) body.get(i - 1)).var
                || ((VarInsnNode) body.get(i - 2)).var != 0
                || !((MethodInsnNode) body.get(i - 4)).owner.equals(CALLBACK)
                || !((MethodInsnNode) body.get(i - 4)).name.equals("<init>")
                || !((MethodInsnNode) body.get(i - 4)).desc.equals("(Ljava/lang/String;ZLjava/lang/Object;)V")
                || !handler.desc.equals("(L" + CALLBACK + ";)V") || !handler.tryCatchBlocks.isEmpty()) {
            return false;
        }
        var ops = code(handler);
        if (ops.size() != 7 || !matches(ops, 0, Opcodes.ALOAD, Opcodes.GETFIELD, Opcodes.ALOAD,
                Opcodes.INVOKEVIRTUAL, Opcodes.CHECKCAST, Opcodes.INVOKEVIRTUAL, Opcodes.RETURN)) {
            return false;
        }
        var get = (MethodInsnNode) ops.get(3);
        var set = (MethodInsnNode) ops.get(5);
        if (((VarInsnNode) ops.get(0)).var != 0 || ((VarInsnNode) ops.get(2)).var != 1
                || !get.desc.equals("()Ljava/lang/Object;") || !get.owner.equals(CALLBACK) || !get.name.equals("getReturnValue")
                || !((TypeInsnNode) ops.get(4)).desc.equals(SECTIONS)
                || !set.desc.equals("(L" + SECTIONS + ";)V")
                || !((FieldInsnNode) ops.get(1)).desc.equals("L" + set.owner + ";")) {
            return false;
        }
        String target = set.owner.replace('/', '.');
        var context = MixinService.getService().getBytecodeProvider().getClassNode(target, false);
        var setter = method(context, set.name, set.desc);
        if ((context.access & Opcodes.ACC_FINAL) == 0 || setter == null || !setter.tryCatchBlocks.isEmpty()
                || !Mixins.getMixinsForClass(target).isEmpty()) {
            return false;
        }
        var store = code(setter);
        return store.size() == 4 && matches(store, 0, Opcodes.ALOAD, Opcodes.ALOAD, Opcodes.PUTFIELD, Opcodes.RETURN)
                && ((VarInsnNode) store.get(0)).var == 0 && ((VarInsnNode) store.get(1)).var == 1
                && ((FieldInsnNode) store.get(2)).owner.equals(set.owner)
                && ((FieldInsnNode) store.get(2)).desc.equals("L" + SECTIONS + ";");
    }

    // Emit only executable instructions and exception regions. Fresh labels avoid mutating Mixin's ClassNode.
    private static byte[] instructions(MethodNode method, Map<AbstractInsnNode, AbstractInsnNode> edits) {
        var writer = new ClassWriter(0);
        writer.visit(Opcodes.V21, Opcodes.ACC_PUBLIC, "Contract", null, "java/lang/Object", null);
        var out = writer.visitMethod(method.access, method.name, method.desc, null, null);
        var labels = new HashMap<LabelNode, LabelNode>();
        for (var op : method.instructions) {
            if (op instanceof LabelNode label) {
                labels.put(label, new LabelNode());
            }
        }
        for (var block : method.tryCatchBlocks) {
            out.visitTryCatchBlock(labels.get(block.start).getLabel(), labels.get(block.end).getLabel(),
                    labels.get(block.handler).getLabel(), block.type);
        }
        for (var op : method.instructions) {
            var normalized = edits.getOrDefault(op, op);
            if (normalized != null && (normalized.getOpcode() >= 0 || normalized instanceof LabelNode)) {
                normalized.clone(labels).accept(out);
            }
        }
        out.visitMaxs(0, 0);
        out.visitEnd();
        return writer.toByteArray();
    }

    static void verifyLevel(ClassNode source, ClassNode node, Consumer<String> veto) throws IOException, ClassNotFoundException {
        for (var baseline : source.methods) {
            if (!CORE.contains(baseline.name) && !baseline.name.startsWith("lambda$prepareChunkRenders")) {
                continue;
            }
            var actual = method(node, baseline.name, baseline.desc);
            String evidence = "LevelRenderer." + baseline.name;
            if (actual == null || !owner(actual).isEmpty()) {
                veto.accept(evidence + (actual == null ? " missing" : " overwritten by " + owner(actual)));
                continue;
            }
            var edits = new HashMap<AbstractInsnNode, AbstractInsnNode>();
            var ops = code(actual);
            for (int i = 0; i < ops.size(); i++) {
                if (!(ops.get(i) instanceof MethodInsnNode call) || !call.owner.equals(node.name)
                        || method(source, call.name, call.desc) != null) {
                    continue;
                }
                var handler = method(node, call.name, call.desc);
                if (handler != null && local(handler) && call.name.contains("$luciora$")) {
                    int start = i;
                    if (call.name.startsWith("wrapOperation$") && ops.get(i - 1) instanceof InvokeDynamicInsnNode) {
                        String name = call.name.endsWith("$draws") ? "iterator" : call.name.endsWith("$remaining") ? "values" : "vertexBufferFaceSize";
                        for (var original : baseline.instructions) {
                            if (original instanceof MethodInsnNode invoke && invoke.name.equals(name)) {
                                start = i - (invoke.getOpcode() == Opcodes.INVOKESTATIC ? 2 : 4);
                                edits.put(call, invoke);
                                break;
                            }
                        }
                    } else if (matches(ops, i - 2, Opcodes.ALOAD, Opcodes.ACONST_NULL)) {
                        start = i - 2;
                        edits.put(call, null);
                    }
                    for (int k = start; k < i; k++) {
                        edits.put(ops.get(k), null);
                    }
                } else if (handler != null && baseline.name.startsWith("prepareChunkRenders") && publication(handler, ops, i)) {
                    for (int k = i - 11; k <= i; k++) {
                        edits.put(ops.get(k), null);
                    }
                } else {
                    veto.accept(evidence + " modified by " + call.name);
                }
            }
            if (!Arrays.equals(instructions(baseline, Map.of()), instructions(actual, edits))) {
                veto.accept(evidence + " instruction mismatch");
            }
        }
    }

    private static final String LAYER = "net/minecraft/client/renderer/chunk/ChunkSectionLayer";
    private static final String BUFFER = "com/mojang/blaze3d/vertex/ByteBufferBuilder";
    private static final String MEMORY = "org/lwjgl/system/MemoryUtil";
    private static final String LOCAL = "com/llamalad7/mixinextras/sugar/ref/LocalRef";

    private static boolean invokes(MethodInsnNode call, String owner, String name, String descriptor) {
        return call.owner.equals(owner) && call.name.equals(name) && call.desc.equals(descriptor);
    }

    private static boolean compilerExtension(ClassNode node, MethodNode method, List<MethodInsnNode> calls) {
        var ops = code(method);
        if (calls.size() == 1 && method.name.contains("$lambda$")) {
            return ops.size() == 6 && matches(ops, 0, Opcodes.ALOAD, Opcodes.ALOAD, Opcodes.ALOAD, Opcodes.ALOAD,
                    Opcodes.INVOKEVIRTUAL, Opcodes.ARETURN) && invokes(calls.getFirst(), node.name, "getOrBeginLayer",
                    "(Ljava/util/Map;Lnet/minecraft/client/renderer/SectionBufferBuilderPack;L" + LAYER + ";)L"
                            + BUILDER.replace('.', '/') + ";");
        }
        if (calls.size() != 2 || !method.tryCatchBlocks.isEmpty()) {
            return false;
        }
        var first = calls.getFirst();
        var last = calls.getLast();
        // A tessellator receives only a layer supplier, block data and the local rendering state.
        if (method.name.startsWith("handler$")) {
            return ops.size() == 15 && matches(ops, 0, Opcodes.ALOAD, Opcodes.NEW, Opcodes.DUP, Opcodes.ALOAD,
                    Opcodes.GETFIELD, Opcodes.ICONST_1, Opcodes.ALOAD, Opcodes.GETFIELD, Opcodes.ALOAD, Opcodes.ALOAD,
                    Opcodes.ALOAD, Opcodes.INVOKEDYNAMIC, Opcodes.INVOKESPECIAL, Opcodes.INVOKEINTERFACE, Opcodes.RETURN)
                    && first.owner.equals(((TypeInsnNode) ops.get(1)).desc) && first.name.equals("<init>")
                    && invokes(last, LOCAL, "set", "(Ljava/lang/Object;)V");
        }
        return method.name.startsWith("redirect$") && ops.size() == 13
                && matches(ops, 0, Opcodes.ALOAD, Opcodes.INVOKEINTERFACE, Opcodes.CHECKCAST,
                        Opcodes.FLOAD, Opcodes.FLOAD, Opcodes.FLOAD, Opcodes.ALOAD, Opcodes.ALOAD, Opcodes.ALOAD,
                        Opcodes.ALOAD, Opcodes.LLOAD, Opcodes.INVOKEVIRTUAL, Opcodes.RETURN)
                && invokes(first, LOCAL, "get", "()Ljava/lang/Object;")
                && invokes(last, ((TypeInsnNode) ops.get(2)).desc, "tesselateBlock",
                        "(FFFLnet/minecraft/client/renderer/block/BlockAndTintGetter;Lnet/minecraft/core/BlockPos;"
                        + "Lnet/minecraft/world/level/block/state/BlockState;Lnet/minecraft/client/renderer/block/dispatch/BlockStateModel;J)V");
    }

    private static boolean tail(MethodNode method, List<MethodInsnNode> calls) {
        var ops = code(method);
        if (!method.tryCatchBlocks.isEmpty()) {
            return false;
        }
        if (calls.size() == 2) {
            return ops.size() == 8 && matches(ops, 0, Opcodes.LLOAD, Opcodes.LDC, Opcodes.LADD, Opcodes.ILOAD,
                    Opcodes.INVOKESTATIC, Opcodes.I2B, Opcodes.INVOKESTATIC, Opcodes.RETURN)
                    && Long.valueOf(4).equals(((LdcInsnNode) ops.get(1)).cst)
                    && invokes(calls.getFirst(), "net/minecraft/util/ARGB", "alpha", "(I)I")
                    && invokes(calls.getLast(), MEMORY, "memPutByte", "(JB)V");
        }
        return calls.size() == 4 && ops.size() == 23 && matches(ops, 0, Opcodes.ALOAD, Opcodes.GETFIELD,
                Opcodes.IFLE, Opcodes.ALOAD, Opcodes.GETFIELD, Opcodes.ALOAD, Opcodes.GETFIELD, Opcodes.INVOKEVIRTUAL,
                Opcodes.IMUL, Opcodes.ISTORE, Opcodes.ALOAD, Opcodes.GETFIELD, Opcodes.ILOAD, Opcodes.INVOKEVIRTUAL,
                Opcodes.LSTORE, Opcodes.ALOAD, Opcodes.GETFIELD, Opcodes.INVOKESTATIC, Opcodes.LLOAD, Opcodes.ILOAD,
                Opcodes.I2L, Opcodes.INVOKESTATIC, Opcodes.RETURN)
                && invokes(calls.get(0), LAYER, "vertexBufferBakedFaceSize", "()I")
                && invokes(calls.get(1), BUFFER, "reserve", "(I)J")
                && invokes(calls.get(2), MEMORY, "memAddress", "(Ljava/nio/ByteBuffer;)J")
                && invokes(calls.get(3), MEMORY, "memCopy", "(JJJ)V");
    }

    static void verifyBuilder(ClassNode source, ClassNode node, boolean compiler, Consumer<String> veto) {
        for (var baseline : source.methods) {
            if (method(node, baseline.name, baseline.desc) == null) {
                veto.accept(node.name + "." + baseline.name + " missing");
            }
        }
        for (var method : node.methods) {
            if (local(method)) {
                continue;
            }
            var calls = new ArrayList<MethodInsnNode>();
            boolean extension = !owner(method).isEmpty();
            for (var op : method.instructions) {
                if (op instanceof MethodInsnNode call) {
                    calls.add(call);
                }
                if (extension && op instanceof FieldInsnNode field && (op.getOpcode() == Opcodes.PUTSTATIC
                        || op.getOpcode() == Opcodes.PUTFIELD && (!field.owner.equals(node.name)
                        || source.fields.stream().anyMatch(f -> f.name.equals(field.name) && !f.name.equals("vertices")
                        && !f.name.equals("bakedQuadCount"))))) {
                    veto.accept(node.name + "." + method.name + " writes " + field.name);
                }
            }
            if (!compiler && method.name.equals("addQuad") && method.desc.endsWith(";FFFIIJ)V")) {
                int reserve = -1;
                int init = -1;
                for (int i = 0; i < calls.size(); i++) {
                    var call = calls.get(i);
                    if (invokes(call, BUFFER, "reserve", "(I)J")) {
                        reserve = i;
                    }
                    if (call.owner.equals(node.name) && call.name.contains("$luciora$")) {
                        var target = method(node, call.name, call.desc);
                        if (target != null && local(target)) {
                            init = i;
                        }
                    }
                }
                if (reserve <= 0 || init != reserve + 1 || !invokes(calls.get(reserve - 1), LAYER, "vertexBufferFaceSize", "()I")
                        || calls.stream().filter(c -> invokes(c, BUFFER, "reserve", "(I)J")).count() != 1) {
                    veto.accept(node.name + ".addQuad untracked face writer " + method.desc);
                }
            }
            if (!extension) {
                continue;
            }
            boolean compatible = compiler ? compilerExtension(node, method, calls)
                    : method.name.startsWith("handler$") ? tail(method, calls)
                    : Set.of("addQuad", "getOrRegisterBakedQuad", "ensureBakedQuadDataCapacity", "nextBakedQuadIndex").contains(method.name)
                    && (method.name.equals("getOrRegisterBakedQuad") || method(source, method.name, method.desc) == null);
            if (!compatible) {
                veto.accept(node.name + " modified by " + method.name);
            }
        }
    }
}
