package dev.luciora.client.renderpearl.spirv;

import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvBuiltInInstanceIndex;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvBuiltInPosition;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvBuiltInVertexIndex;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvCapabilitySampledBuffer;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationLocation;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDimBuffer;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvImageFormatR32ui;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpBitFieldSExtract;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpBitFieldUExtract;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpBitcast;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpBitwiseAnd;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpBitwiseOr;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpBranch;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpBranchConditional;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpCompositeConstruct;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpCompositeExtract;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpCompositeInsert;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpConvertSToF;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpConvertUToF;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpExtInst;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFAdd;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFDiv;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFMul;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFOrdGreaterThan;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFOrdLessThan;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpIAdd;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpIEqual;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpIMul;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpINotEqual;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpImageFetch;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpLabel;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpLoad;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpLogicalAnd;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpPhi;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpSelect;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpSelectionMerge;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpShiftLeftLogical;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpShiftRightLogical;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeImage;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeVector;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpUDiv;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpUGreaterThanEqual;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpULessThanEqual;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpUMod;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassInput;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassOutput;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassUniformConstant;

import dev.luciora.client.renderpearl.spirv.SpirvModule.Inst;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

final class PointSpriteWrapper {
    private static final int GLSL_UNPACK_HALF_2X16 = 62;
    private final EntryPointWrapper e;
    private final SpirvModule m;
    private final Map<Integer, Integer> buffers = new HashMap<>();
    private int words, corner, pointSize;

    PointSpriteWrapper(EntryPointWrapper entry) {
        e = entry;
        m = entry.m;
    }
    private int op(int opcode, int type, int... args) {
        return e.op(opcode, type, args);
    }
    private int u(int value) {
        return e.u(value);
    }
    private int add(int a, int b) {
        return op(SpvOpIAdd, e.uint, a, b);
    }
    private int buffer(int slot) {
        return buffers.computeIfAbsent(slot, k -> {
            if (words == 0) {
                m.capability(SpvCapabilitySampledBuffer);
                words = m.type(SpvOpTypeImage, e.uint, SpvDimBuffer, 0, 0, 0, 1, SpvImageFormatR32ui);
            }
            int id = m.variable(SpvStorageClassUniformConstant, words);
            m.name(id, k < 0 ? "LcPointIndices" : "LcPointVertex" + k);
            ResourceBindingRewriter.binding(m, id, 3, k < 0 ? 2 : 3 + k);
            return id;
        });
    }
    private int word(int buffer, int address) {
        int image = op(SpvOpLoad, words, buffer);
        int value = op(SpvOpImageFetch, m.type(SpvOpTypeVector, e.uint, 4), image, op(SpvOpShiftRightLogical, e.uint, address, u(2)));
        return op(SpvOpCompositeExtract, e.uint, value, 0);
    }
    private int bits(int buffer, int address, int width) {
        int value = u(0);
        for (int i = 0; i < width / 8; i++) {
            int pos = i == 0 ? address : add(address, u(i));
            int shift = op(SpvOpShiftLeftLogical, e.uint, op(SpvOpBitwiseAnd, e.uint, pos, u(3)), u(3));
            int b = op(SpvOpBitFieldUExtract, e.uint, word(buffer, pos), shift, u(8));
            value = i == 0 ? b : op(SpvOpBitwiseOr, e.uint, value, op(SpvOpShiftLeftLogical, e.uint, b, u(i * 8)));
        }
        return value;
    }
    private int attribute(SpirvPipelineTransformer.Attribute a, int id, int logical) {
        int base = add(e.param(8 + a.slot()), op(SpvOpIMul, e.uint, logical, u(a.stride())));
        var t = m.def(m.pointee(id));
        int count = t.op() == SpvOpTypeVector ? t.get(2) : 1;
        int scalar = t.op() == SpvOpTypeVector ? t.get(1) : m.pointee(id);
        int[] values = new int[count];
        int width = a.bits();
        for (int i = 0; i < count; i++) {
            int value = bits(buffer(a.slot()), add(base, u(a.offset() + i * width / 8)), width);
            values[i] = switch (a.encoding()) {
                case "UINT" -> value;
                case "SINT" -> op(SpvOpBitFieldSExtract, e.sint, op(SpvOpBitcast, e.sint, value), u(0), u(width));
                case "FLOAT" -> {
                    if (width == 32)
                        yield op(SpvOpBitcast, e.fp, value);
                    int unpack = op(SpvOpExtInst, m.type(SpvOpTypeVector, e.fp, 2), m.glsl(), GLSL_UNPACK_HALF_2X16, value);
                    yield op(SpvOpCompositeExtract, e.fp, unpack, 0);
                }
                case "UNORM" -> op(SpvOpFDiv, e.fp, op(SpvOpConvertUToF, e.fp, value), e.f((1 << width) - 1));
                case "SNORM" -> {
                    int signed = op(SpvOpBitFieldSExtract, e.sint, op(SpvOpBitcast, e.sint, value), u(0), u(width));
                    int fraction = op(SpvOpFDiv, e.fp, op(SpvOpConvertSToF, e.fp, signed), e.f((1 << (width - 1)) - 1));
                    yield op(SpvOpSelect, e.fp, op(SpvOpFOrdLessThan, e.bool, fraction, e.f(-1)), e.f(-1), fraction);
                }
                default -> throw SpirvModule.invalid("unsupported vertex encoding " + a.encoding());
            };
            if (m.def(values[i]).get(0) != scalar)
                throw SpirvModule.invalid("incompatible vertex format for " + a.name());
        }
        return count == 1 ? values[0] : op(SpvOpCompositeConstruct, m.pointee(id), values);
    }
    void before(List<SpirvPipelineTransformer.Attribute> attributes, int vertex, int instance, int size) {
        var inputs = m.globals(SpvStorageClassInput);
        if (vertex != 0)
            DeadVaryingPruner.privatize(m, vertex);
        if (instance != 0)
            DeadVaryingPruner.privatize(m, instance);
        int hw = op(SpvOpBitcast, e.uint, e.load(e.input(SpvBuiltInVertexIndex, e.sint)));
        corner = op(SpvOpUMod, e.uint, hw, u(6));
        int point = op(SpvOpUDiv, e.uint, hw, u(6));
        int inst = add(e.param(1), op(SpvOpBitcast, e.uint, e.load(e.input(SpvBuiltInInstanceIndex, e.sint))));
        int stride = e.param(5), offset = e.param(4), first = e.param(0);
        int indexed = m.id(), sequential = m.id(), shortIndex = m.id(), wideIndex = m.id(), fetched = m.id(), merged = m.id();
        int hasIndex = op(SpvOpINotEqual, e.bool, stride, u(0));
        e.body.add(new Inst(SpvOpSelectionMerge, merged, 0));
        e.body.add(new Inst(SpvOpBranchConditional, hasIndex, indexed, sequential));
        e.body.add(new Inst(SpvOpLabel, indexed));
        int addr = add(offset, op(SpvOpIMul, e.uint, point, stride));
        int isShort = op(SpvOpIEqual, e.bool, stride, u(2));
        e.body.add(new Inst(SpvOpSelectionMerge, fetched, 0));
        e.body.add(new Inst(SpvOpBranchConditional, isShort, shortIndex, wideIndex));
        e.body.add(new Inst(SpvOpLabel, shortIndex));
        int small = bits(buffer(-1), addr, 16);
        e.body.add(new Inst(SpvOpBranch, fetched));
        e.body.add(new Inst(SpvOpLabel, wideIndex));
        int wide = word(buffer(-1), addr);
        e.body.add(new Inst(SpvOpBranch, fetched));
        e.body.add(new Inst(SpvOpLabel, fetched));
        int index = op(SpvOpPhi, e.uint, small, shortIndex, wide, wideIndex);
        e.body.add(new Inst(SpvOpBranch, merged));
        e.body.add(new Inst(SpvOpLabel, sequential));
        e.body.add(new Inst(SpvOpBranch, merged));
        e.body.add(new Inst(SpvOpLabel, merged));
        int logical = add(op(SpvOpPhi, e.uint, index, fetched, point, sequential), first);
        if (vertex != 0)
            e.store(vertex, op(SpvOpBitcast, m.pointee(vertex), logical));
        if (instance != 0)
            e.store(instance, op(SpvOpBitcast, m.pointee(instance), inst));
        for (int id : inputs) {
            if (m.decoration(id, -1, SpvDecorationLocation, -1) < 0)
                continue;
            String name = m.name(id);
            var a = attributes.stream()
                        .filter(attr -> attr.name().equals(name))
                        .findFirst()
                        .orElseThrow(() -> SpirvModule.invalid("missing vertex attribute " + name));
            int type = m.pointee(id);
            if (a.slot() < 0 || a.slot() >= 16 || a.components() < (m.def(type).op() == SpvOpTypeVector ? m.def(type).get(2) : 1))
                throw SpirvModule.invalid("invalid point vertex layout");
            DeadVaryingPruner.privatize(m, id);
            e.store(id, attribute(a, id, a.perInstance() ? inst : logical));
        }
        pointSize = size;
        if (size != 0)
            e.store(size, e.f(1));
    }
    void after(int coord) {
        int right = op(SpvOpLogicalAnd, e.bool, op(SpvOpUGreaterThanEqual, e.bool, corner, u(1)), op(SpvOpULessThanEqual, e.bool, corner, u(3)));
        int bottom =
            op(SpvOpLogicalAnd, e.bool, op(SpvOpUGreaterThanEqual, e.bool, corner, u(2)), op(SpvOpULessThanEqual, e.bool, corner, u(4)));
        if (coord != 0) {
            int x = op(SpvOpSelect, e.fp, right, e.f(1), e.f(0));
            int y = op(SpvOpSelect, e.fp, bottom, e.f(1), e.f(0));
            e.store(coord, op(SpvOpCompositeConstruct, m.pointee(coord), x, y));
        }
        int position = EntryPointWrapper.builtin(m, SpvStorageClassOutput, SpvBuiltInPosition);
        int clip = e.load(position);
        int size = pointSize == 0 ? e.f(1) : e.load(pointSize);
        size = op(SpvOpSelect, e.fp, op(SpvOpFOrdGreaterThan, e.bool, size, e.f(0)), size, e.f(0));
        for (int i = 0; i < 2; i++) {
            int sign = op(SpvOpSelect, e.fp, i == 0 ? right : bottom, e.f(1), e.f(-1));
            int delta = op(SpvOpFMul, e.fp, op(SpvOpFMul, e.fp, sign, size), op(SpvOpBitcast, e.fp, e.param(2 + i)));
            int shifted = op(SpvOpFAdd, e.fp, op(SpvOpCompositeExtract, e.fp, clip, i),
                             op(SpvOpFMul, e.fp, delta, op(SpvOpCompositeExtract, e.fp, clip, 3)));
            clip = op(SpvOpCompositeInsert, m.pointee(position), shifted, clip, i);
        }
        e.store(position, clip);
    }
}
