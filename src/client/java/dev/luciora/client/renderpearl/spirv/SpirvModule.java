package dev.luciora.client.renderpearl.spirv;

import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpAccessChain;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpBitcast;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpBitwiseAnd;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpBranch;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpBranchConditional;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpCapability;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpCompositeConstruct;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpCompositeExtract;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpCompositeInsert;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpConstant;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpConstantTrue;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpCopyObject;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpDecorate;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpDecorateId;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpEntryPoint;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpExecutionMode;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpExecutionModeId;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpExtInstImport;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFunction;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFunctionCall;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFunctionEnd;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpIAdd;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpIMul;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpInBoundsAccessChain;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpLabel;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpLine;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpLoad;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpMemberDecorate;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpMemberName;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpMemoryModel;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpModuleProcessed;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpName;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpNoLine;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpPhi;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpSampledImage;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpSelect;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpShiftRightLogical;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpSource;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpSourceContinued;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpSourceExtension;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpSpecConstantOp;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpStore;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpString;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeArray;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeFunction;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeInt;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypePointer;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeRuntimeArray;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeStruct;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeVoid;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpUndef;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpVariable;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassInput;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassOutput;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.IntBuffer;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.HashSet;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;

/** Single-entry Vulkan shader module. Operands exclude the instruction header. */
public final class SpirvModule {
    record Inst(int op, int... a) {
        int get(int i) {
            if (i < 0 || i >= a.length)
                throw invalid("missing operand " + i + " in opcode " + op);
            return a[i];
        }
    }

    private final int[] header;
    private final List<Inst> preamble = new ArrayList<>();
    private final List<Inst> names = new ArrayList<>();
    private final List<Inst> annotations = new ArrayList<>();
    private record DecoratedMember(int id, int member) {}
    private final Map<DecoratedMember, List<Inst>> decorationIndex = new HashMap<>();
    private final List<Inst> declarations = new ArrayList<>();
    final List<Inst> code = new ArrayList<>();
    private final Map<Integer, Inst> defs = new HashMap<>();
    private final Map<Integer, String> labels = new HashMap<>();
    private final Map<List<Integer>, Integer> interned = new HashMap<>();
    private Inst entry;
    final Set<Integer> interfaces = new LinkedHashSet<>();

    public SpirvModule(IntBuffer input) {
        var words = input.duplicate();
        if (words.remaining() < 5)
            throw invalid("truncated header");
        header = new int[5];
        words.get(header);
        if (header[0] != 0x07230203 || header[1] < 0x10000 || header[1] > 0x10500 || header[3] < 1 || header[3] > 0x3fffff || header[4] != 0)
            throw invalid("invalid header");
        boolean functions = false;
        while (words.hasRemaining()) {
            int first = words.get(), count = first >>> 16;
            if (count == 0 || count - 1 > words.remaining())
                throw invalid("invalid instruction length");
            var args = new int[count - 1];
            words.get(args);
            int op = first & 0xffff;
            var inst = new Inst(op, args);
            if (op == SpvOpLine || op == SpvOpNoLine || op == SpvOpSource || op == SpvOpSourceContinued || op == SpvOpSourceExtension ||
                op == SpvOpModuleProcessed)
                continue;
            functions |= op == SpvOpFunction;
            if (functions) {
                code.add(inst);
                if (op == SpvOpLabel)
                    define(inst.get(0), inst);
                else if (op == SpvOpFunction || (args.length >= 2 && defs.containsKey(args[0]) && isType(defs.get(args[0]).op)))
                    define(inst.get(1), inst);
            } else if (op == SpvOpEntryPoint) {
                if (entry != null || args.length < 3)
                    throw invalid("expected one entry point");
                entry = inst;
                int after = stringEnd(args, 2);
                for (int i = after; i < args.length; i++)
                    interfaces.add(args[i]);
                preamble.add(inst);
            } else if (op == SpvOpName || op == SpvOpMemberName) {
                names.add(inst);
                if (op == SpvOpName)
                    labels.put(inst.get(0), string(args, 1));
            } else if (op == SpvOpDecorate || op == SpvOpMemberDecorate || op == SpvOpDecorateId) {
                addDecoration(inst);
            } else if (op == SpvOpString) {
                define(inst.get(0), inst);
                names.add(inst);
            } else if (isType(op) || op == SpvOpVariable || (op >= SpvOpConstantTrue && op <= SpvOpSpecConstantOp) || op == SpvOpUndef) {
                int id = inst.get(isType(op) ? 0 : 1);
                define(id, inst);
                declarations.add(inst);
                if (canIntern(op))
                    interned.put(key(op, args, isType(op) ? 1 : 2, isType(op) ? 0 : args[0]), id);
            } else {
                if (op == SpvOpExtInstImport)
                    define(inst.get(0), inst);
                preamble.add(inst);
            }
        }
        if (entry == null || def(entry.get(1)).op != SpvOpFunction)
            throw invalid("missing entry function");
        validateFunctions();
    }

    // shaderc supplies validated source instructions. Check the SSA operands and control flow rewritten by the passes.
    private void validateFunctions() {
        var available = new HashSet<Integer>();
        var globals = new HashSet<Integer>();
        for (var inst : declarations) {
            int id = inst.get(isType(inst.op) ? 0 : 1);
            available.add(id);
            if (inst.op == SpvOpVariable)
                globals.add(id);
        }
        for (int id : interfaces)
            if (!globals.contains(id))
                throw invalid("invalid entry interface " + id);
        boolean function = false;
        for (var inst : code) {
            if (inst.op == SpvOpFunction) {
                if (function)
                    throw invalid("nested function");
                function = true;
            } else if (!function) {
                throw invalid("instruction outside function");
            } else if (inst.op == SpvOpFunctionEnd) {
                function = false;
            }
            int first = 2;
            int last = switch (inst.op) {
                case SpvOpStore -> {
                    first = 0;
                    yield 2;
                }
                case SpvOpLoad, SpvOpCopyObject, SpvOpCompositeExtract, SpvOpBitcast -> 3;
                case SpvOpCompositeInsert, SpvOpSampledImage, SpvOpIAdd, SpvOpIMul, SpvOpBitwiseAnd, SpvOpShiftRightLogical -> 4;
                case SpvOpAccessChain, SpvOpInBoundsAccessChain, SpvOpCompositeConstruct, SpvOpSelect -> inst.a.length;
                case SpvOpFunctionCall -> {
                    if (def(inst.get(2)).op != SpvOpFunction)
                        throw invalid("invalid callee");
                    first = 3;
                    yield inst.a.length;
                }
                case SpvOpBranch, SpvOpBranchConditional -> {
                    int target = inst.op == SpvOpBranch ? 0 : 1;
                    if (def(inst.get(target)).op != SpvOpLabel || (target == 1 && def(inst.get(2)).op != SpvOpLabel))
                        throw invalid("invalid branch target");
                    first = 0;
                    yield target;
                }
                case SpvOpPhi -> {
                    if (inst.a.length < 4 || (inst.a.length & 1) != 0)
                        throw invalid("invalid phi operands");
                    for (int i = 2; i < inst.a.length; i += 2) {
                        def(inst.get(i));
                        if (def(inst.get(i + 1)).op != SpvOpLabel)
                            throw invalid("invalid phi predecessor");
                    }
                    yield first;
                }
                default -> first;
            };
            for (int i = first; i < last; i++) {
                int id = inst.get(i);
                if (!available.contains(id))
                    throw invalid("operand used before definition " + id);
                if (header[1] >= 0x10400 && globals.contains(id) && !interfaces.contains(id))
                    throw invalid("global missing from entry interface " + id);
            }
            if (inst.a.length >= 2 && defs.get(inst.get(1)) == inst)
                available.add(inst.get(1));
        }
        if (function)
            throw invalid("unterminated function");
    }
    private static boolean isType(int op) {
        return op >= SpvOpTypeVoid && op <= SpvOpTypeFunction;
    }
    private static boolean canIntern(int op) {
        return isType(op) && op != SpvOpTypeStruct && op != SpvOpTypeArray && op != SpvOpTypeRuntimeArray || op == SpvOpConstant;
    }
    private void define(int id, Inst inst) {
        if (id <= 0 || id >= header[3] || defs.putIfAbsent(id, inst) != null)
            throw invalid("invalid or duplicate id " + id);
    }
    static IllegalArgumentException invalid(String detail) {
        return new IllegalArgumentException("SPIR-V: " + detail);
    }
    private static int stringEnd(int[] words, int start) {
        for (int i = start; i < words.length; i++) {
            for (int b = 0; b < 32; b += 8)
                if (((words[i] >>> b) & 255) == 0)
                    return i + 1;
        }
        throw invalid("unterminated literal string");
    }
    static String string(int[] words, int start) {
        int end = stringEnd(words, start);
        var bytes = ByteBuffer.allocate(4 * (end - start)).order(ByteOrder.LITTLE_ENDIAN);
        bytes.asIntBuffer().put(words, start, end - start);
        int size = 0;
        while (bytes.get(size) != 0)
            size++;
        return new String(bytes.array(), 0, size, StandardCharsets.UTF_8);
    }
    static int[] literal(String name) {
        byte[] utf = name.getBytes(StandardCharsets.UTF_8);
        var bytes = ByteBuffer.allocate((utf.length + 4) & ~3).order(ByteOrder.LITTLE_ENDIAN);
        bytes.put(utf).rewind();
        int[] words = new int[bytes.capacity() / 4];
        bytes.asIntBuffer().get(words);
        return words;
    }
    static int[] concat(int[] first, int... rest) {
        int[] result = Arrays.copyOf(first, first.length + rest.length);
        System.arraycopy(rest, 0, result, first.length, rest.length);
        return result;
    }
    private static List<Integer> key(int op, int[] args, int first, int type) {
        var key = new ArrayList<Integer>(args.length + 2);
        key.add(op);
        key.add(type);
        for (int i = first; i < args.length; i++)
            key.add(args[i]);
        return key;
    }
    int id() {
        if (header[3] >= 0x3fffff)
            throw invalid("module id limit exceeded");
        return header[3]++;
    }
    Inst def(int id) {
        var result = defs.get(id);
        if (result == null)
            throw invalid("undefined id " + id);
        return result;
    }
    int type(int op, int... args) {
        if (canIntern(op)) {
            var k = key(op, args, 0, 0);
            Integer found = interned.get(k);
            if (found != null)
                return found;
            int id = newType(op, args);
            interned.put(k, id);
            return id;
        }
        return newType(op, args);
    }
    private int newType(int op, int[] args) {
        int id = id();
        declare(id, new Inst(op, concat(new int[] {id}, args)));
        return id;
    }
    int constant(int type, int bits) {
        return interned.computeIfAbsent(key(SpvOpConstant, new int[] {bits}, 0, type), ignored -> {
            int id = id();
            declare(id, new Inst(SpvOpConstant, type, id, bits));
            return id;
        });
    }
    int uint() {
        return type(SpvOpTypeInt, 32, 0);
    }
    int u32(int value) {
        return constant(uint(), value);
    }
    int pointee(int variable) {
        return def(def(variable).get(0)).get(2);
    }
    int pointer(int storage, int data) {
        return type(SpvOpTypePointer, storage, data);
    }
    void declare(int id, Inst inst) {
        define(id, inst);
        declarations.add(inst);
    }
    int variable(int storage, int type) {
        int id = id();
        declare(id, new Inst(SpvOpVariable, pointer(storage, type), id, storage));
        if (header[1] >= 0x10400 || storage == SpvStorageClassInput || storage == SpvStorageClassOutput)
            interfaces.add(id);
        return id;
    }
    void retypeVariable(int id, int storage, int type) {
        var old = def(id);
        declarations.remove(old);
        old.a[0] = pointer(storage, type);
        old.a[2] = storage;
        declarations.add(old);
        if (header[1] < 0x10400 && storage != SpvStorageClassInput && storage != SpvStorageClassOutput)
            interfaces.remove(id);
    }
    List<Integer> globals(int storage) {
        return declarations.stream().filter(i -> i.op == SpvOpVariable && i.get(2) == storage).map(i -> i.get(1)).toList();
    }
    String name(int id) {
        return labels.getOrDefault(id, "");
    }
    void name(int id, String name) {
        names.removeIf(i -> i.op == SpvOpName && i.get(0) == id);
        names.add(new Inst(SpvOpName, concat(new int[] {id}, literal(name))));
        labels.put(id, name);
    }
    void memberName(int id, int member, String name) {
        names.removeIf(i -> i.op == SpvOpMemberName && i.get(0) == id && i.get(1) == member);
        names.add(new Inst(SpvOpMemberName, concat(new int[] {id, member}, literal(name))));
    }
    private void addDecoration(Inst inst) {
        annotations.add(inst);
        if (inst.op == SpvOpDecorate || inst.op == SpvOpMemberDecorate) {
            var key = new DecoratedMember(inst.get(0), inst.op == SpvOpDecorate ? -1 : inst.get(1));
            decorationIndex.computeIfAbsent(key, ignored -> new ArrayList<>()).add(inst);
        }
    }

    List<Inst> decorations(int id, int member) {
        return List.copyOf(decorationIndex.getOrDefault(new DecoratedMember(id, member), List.of()));
    }

    int decoration(int id, int member, int kind, int fallback) {
        int k = member < 0 ? 1 : 2;
        for (var inst : decorationIndex.getOrDefault(new DecoratedMember(id, member), List.of())) {
            if (inst.get(k) == kind)
                return inst.a.length == k + 1 ? 1 : inst.get(k + 1);
        }
        return fallback;
    }

    void undecorate(int id, int kind) {
        var indexed = decorationIndex.get(new DecoratedMember(id, -1));
        if (indexed != null)
            indexed.removeIf(i -> i.get(1) == kind);
        annotations.removeIf(i -> i.op == SpvOpDecorate && i.get(0) == id && i.get(1) == kind);
    }

    void decorate(int id, int kind, int... values) {
        undecorate(id, kind);
        addDecoration(new Inst(SpvOpDecorate, concat(new int[] {id, kind}, values)));
    }

    void memberDecorate(int id, int member, int kind, int... values) {
        addDecoration(new Inst(SpvOpMemberDecorate, concat(new int[] {id, member, kind}, values)));
    }

    void removeVariable(int id) {
        declarations.remove(def(id));
        interfaces.remove(id);
        forgetResult(id);
    }
    void forgetResult(int id) {
        names.removeIf(i -> i.op == SpvOpName && i.get(0) == id);
        annotations.removeIf(i -> i.get(0) == id);
        decorationIndex.keySet().removeIf(key -> key.id == id);
        labels.remove(id);
        defs.remove(id);
    }
    void entry(int id, String name) {
        var replacement = new Inst(SpvOpEntryPoint, concat(new int[] {entry.get(0), id}, literal(name)));
        preamble.set(preamble.indexOf(entry), replacement);
        for (var inst : preamble)
            if ((inst.op == SpvOpExecutionMode || inst.op == SpvOpExecutionModeId) && inst.get(0) == entry.get(1))
                inst.a[0] = id;
        entry = replacement;
    }
    int entryId() {
        return entry.get(1);
    }
    void capability(int capability) {
        if (preamble.stream().noneMatch(i -> i.op == SpvOpCapability && i.get(0) == capability))
            preamble.addFirst(new Inst(SpvOpCapability, capability));
    }
    int model() {
        return entry.get(0);
    }
    int glsl() {
        for (var i : preamble)
            if (i.op == SpvOpExtInstImport && string(i.a, 1).equals("GLSL.std.450"))
                return i.get(0);
        int id = id();
        int index = 0;
        while (preamble.get(index).op != SpvOpMemoryModel)
            index++;
        preamble.add(index, new Inst(SpvOpExtInstImport, concat(new int[] {id}, literal("GLSL.std.450"))));
        return id;
    }
    int emit(List<Inst> dest, int op, int type, int... operands) {
        int id = id();
        var inst = new Inst(op, concat(new int[] {type, id}, operands));
        dest.add(inst);
        define(id, inst);
        return id;
    }
    public byte[] bytes() {
        var all = new ArrayList<>(preamble);
        for (int id : interfaces)
            if (def(id).op != SpvOpVariable)
                throw invalid("invalid interface id " + id);
        int[] operands = Arrays.copyOf(entry.a, stringEnd(entry.a, 2));
        all.set(all.indexOf(entry), new Inst(SpvOpEntryPoint, concat(operands, interfaces.stream().mapToInt(Integer::intValue).toArray())));
        all.addAll(names);
        all.addAll(annotations);
        all.addAll(declarations);
        all.addAll(code);
        int words = header.length;
        for (var i : all)
            words = Math.addExact(words, i.a.length + 1);
        var out = ByteBuffer.allocate(Math.multiplyExact(4, words)).order(ByteOrder.LITTLE_ENDIAN);
        var data = out.asIntBuffer();
        data.put(header);
        for (var i : all) {
            if (i.a.length >= 65535)
                throw invalid("instruction exceeds word limit");
            data.put(((i.a.length + 1) << 16) | i.op).put(i.a);
        }
        return out.array();
    }
}
