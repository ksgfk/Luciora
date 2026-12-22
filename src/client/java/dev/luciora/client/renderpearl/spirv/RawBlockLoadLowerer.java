package dev.luciora.client.renderpearl.spirv;

import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationArrayStride;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationBlock;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationMatrixStride;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationOffset;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationRowMajor;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpAccessChain;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpBitcast;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpBitwiseAnd;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpCompositeConstruct;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpConstant;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpCopyObject;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpIAdd;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpIMul;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpINotEqual;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpInBoundsAccessChain;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpLoad;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpShiftRightLogical;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeArray;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeBool;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeFloat;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeInt;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeMatrix;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeStruct;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeVector;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassPushConstant;

import dev.luciora.client.renderpearl.spirv.SpirvModule.Inst;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/** Lowers logical pointers to word offsets in the block's explicitly decorated memory layout. */
final class RawBlockLoadLowerer {
    private record Layout(int matrixStride, boolean rowMajor, int vectorStride) {
        static final Layout PLAIN = new Layout(0, false, 1);
    }
    private record Address(int block, int storage, int type, int word, Layout layout) {}
    private final SpirvModule m;
    private final Map<Integer, Address> pointers = new HashMap<>();
    private final List<Inst> body = new ArrayList<>();

    RawBlockLoadLowerer(SpirvModule module) {
        m = module;
    }

    int bytes(int type) {
        return Math.multiplyExact(4, size(type, Layout.PLAIN));
    }

    private int stride(int bytes) {
        if (bytes < 0 || bytes % 4 != 0)
            throw SpirvModule.invalid("unaligned block member");
        return bytes / 4;
    }
    private int decorated(int type, int member, int kind) {
        return stride(m.decoration(type, member, kind, -1));
    }
    private Layout layout(int type, int member) {
        return new Layout(stride(m.decoration(type, member, SpvDecorationMatrixStride, 0)),
                          m.decoration(type, member, SpvDecorationRowMajor, 0) != 0, 1);
    }
    private int size(int type, Layout layout) {
        var t = m.def(type);
        return switch (t.op()) {
            case SpvOpTypeInt, SpvOpTypeFloat -> {
                if (t.get(1) != 32)
                    throw SpirvModule.invalid("unsupported block scalar width");
                yield 1;
            }
            case SpvOpTypeBool -> 1;
            case SpvOpTypeVector -> Math.multiplyExact(t.get(2), size(t.get(1), Layout.PLAIN));
            case SpvOpTypeMatrix -> Math.multiplyExact(layout.matrixStride, layout.rowMajor ? m.def(t.get(1)).get(2) : t.get(2));
            case SpvOpTypeArray -> Math.multiplyExact(decorated(type, -1, SpvDecorationArrayStride), m.def(t.get(2)).get(2));
            case SpvOpTypeStruct -> {
                int end = 0;
                for (int j = 1; j < t.a().length; j++)
                    end = Math.max(end, Math.addExact(decorated(type, j - 1, SpvDecorationOffset), size(t.get(j), layout(type, j - 1))));
                yield end;
            }
            default -> throw SpirvModule.invalid("unsupported block type " + t.op());
        };
    }

    void block(int id, String name, int capacity) {
        int original = m.pointee(id), storage = m.def(id).get(2);
        int vectors = Math.ceilDiv(capacity, 16);
        if (vectors <= 0 || vectors > 4096 || storage == SpvStorageClassPushConstant && capacity > 128)
            throw SpirvModule.invalid("unsupported block size " + capacity);
        int array = m.type(SpvOpTypeArray, m.type(SpvOpTypeVector, m.uint(), 4), m.u32(vectors));
        m.decorate(array, SpvDecorationArrayStride, 16);
        int block = m.type(SpvOpTypeStruct, array);
        m.decorate(block, SpvDecorationBlock);
        m.memberDecorate(block, 0, SpvDecorationOffset, 0);
        m.memberName(block, 0, "raw");
        m.name(block, name);
        m.name(id, name + "Instance");
        pointers.put(id, new Address(id, storage, original, m.u32(0), Layout.PLAIN));
        m.retypeVariable(id, storage, block);
    }

    void run() {
        if (pointers.isEmpty())
            return;
        for (var i : m.code) {
            switch (i.op()) {
                case SpvOpAccessChain, SpvOpInBoundsAccessChain -> {
                    var addr = pointers.get(i.get(2));
                    if (addr != null) {
                        for (int j = 3; j < i.a().length; j++)
                            addr = index(addr, i.get(j));
                        pointers.put(i.get(1), addr);
                        continue;
                    }
                }
                case SpvOpCopyObject -> {
                    var addr = pointers.get(i.get(2));
                    if (addr != null) {
                        pointers.put(i.get(1), addr);
                        continue;
                    }
                }
                case SpvOpLoad -> {
                    var addr = pointers.get(i.get(2));
                    if (addr != null) {
                        if (addr.type != i.get(0))
                            throw SpirvModule.invalid("inconsistent block load");
                        body.add(new Inst(SpvOpCopyObject, addr.type, i.get(1), load(addr)));
                        continue;
                    }
                }
                default -> {
                }
            }
            body.add(i);
        }
        // Debug names and precision decorations can refer to eliminated access-chain results.
        for (var e : pointers.entrySet())
            if (e.getKey() != e.getValue().block)
                m.forgetResult(e.getKey());
        m.code.clear();
        m.code.addAll(body);
    }

    private int calc(int op, int a, int b) {
        var lhs = m.def(a);
        if (lhs.op() == SpvOpConstant) {
            int x = lhs.get(2);
            return m.u32(switch (op) {
                case SpvOpIMul -> x *b;
                case SpvOpIAdd -> x + b;
                case SpvOpShiftRightLogical -> x >>> b;
                case SpvOpBitwiseAnd -> x & b;
                default -> throw new AssertionError();
            });
        }
        if (op == SpvOpIMul && b == 1 || op == SpvOpIAdd && b == 0)
            return a;
        return m.emit(body, op, m.uint(), a, m.u32(b));
    }
    private Address index(Address base, int subscript) {
        var t = m.def(base.type);
        int type, delta;
        Layout next = base.layout;
        if (t.op() == SpvOpTypeStruct) {
            int member = m.def(subscript).get(2);
            type = t.get(member + 1);
            next = layout(base.type, member);
            delta = m.u32(decorated(base.type, member, SpvDecorationOffset));
        } else {
            type = t.get(1);
            int step = switch (t.op()) {
                case SpvOpTypeArray -> decorated(base.type, -1, SpvDecorationArrayStride);
                case SpvOpTypeMatrix -> {
                    next = new Layout(0, false, base.layout.rowMajor ? base.layout.matrixStride : 1);
                    yield base.layout.rowMajor ? 1 : base.layout.matrixStride;
                }
                case SpvOpTypeVector -> base.layout.vectorStride;
                default -> throw SpirvModule.invalid("unexpected indexed block type");
            };
            var idx = m.def(subscript);
            int unsigned = idx.op() == SpvOpConstant ? m.u32(idx.get(2))
                           : idx.get(0) == m.uint()  ? subscript
                                                     : m.emit(body, SpvOpBitcast, m.uint(), subscript);
            delta = calc(SpvOpIMul, unsigned, step);
        }
        var d = m.def(delta);
        var b = m.def(base.word);
        int word = d.op() == SpvOpConstant   ? calc(SpvOpIAdd, base.word, d.get(2))
                   : b.op() == SpvOpConstant ? calc(SpvOpIAdd, delta, b.get(2))
                                             : m.emit(body, SpvOpIAdd, m.uint(), base.word, delta);
        return new Address(base.block, base.storage, type, word, next);
    }
    private int load(Address addr) {
        var t = m.def(addr.type);
        int count = switch (t.op()) {
            case SpvOpTypeVector, SpvOpTypeMatrix -> t.get(2);
            case SpvOpTypeStruct -> t.a().length - 1;
            case SpvOpTypeArray -> m.def(t.get(2)).get(2);
            default -> 0;
        };
        if (count > 0) {
            int[] members = new int[count];
            for (int i = 0; i < count; i++)
                members[i] = load(index(addr, m.u32(i)));
            return m.emit(body, SpvOpCompositeConstruct, addr.type, members);
        }
        int vector = calc(SpvOpShiftRightLogical, addr.word, 2), channel = calc(SpvOpBitwiseAnd, addr.word, 3);
        int ptr = m.emit(body, SpvOpAccessChain, m.pointer(addr.storage, m.uint()), addr.block, m.u32(0), vector, channel);
        int value = m.emit(body, SpvOpLoad, m.uint(), ptr);
        if (addr.type == m.uint())
            return value;
        if (t.op() == SpvOpTypeBool)
            return m.emit(body, SpvOpINotEqual, addr.type, value, m.u32(0));
        return m.emit(body, SpvOpBitcast, addr.type, value);
    }
}
