package dev.luciora.client.renderpearl.spirv;

import static org.lwjgl.util.spvc.Spv.SpvBuiltInPosition;
import static org.lwjgl.util.spvc.Spv.SpvCapabilitySampledBuffer;
import static org.lwjgl.util.spvc.Spv.SpvDecorationArrayStride;
import static org.lwjgl.util.spvc.Spv.SpvDecorationBlock;
import static org.lwjgl.util.spvc.Spv.SpvDecorationBuiltIn;
import static org.lwjgl.util.spvc.Spv.SpvDecorationLocation;
import static org.lwjgl.util.spvc.Spv.SpvDecorationOffset;
import static org.lwjgl.util.spvc.Spv.SpvDimBuffer;
import static org.lwjgl.util.spvc.Spv.SpvImageFormatR32ui;
import static org.lwjgl.util.spvc.Spv.SpvOpAccessChain;
import static org.lwjgl.util.spvc.Spv.SpvOpBitcast;
import static org.lwjgl.util.spvc.Spv.SpvOpBitwiseAnd;
import static org.lwjgl.util.spvc.Spv.SpvOpBranch;
import static org.lwjgl.util.spvc.Spv.SpvOpBranchConditional;
import static org.lwjgl.util.spvc.Spv.SpvOpCompositeExtract;
import static org.lwjgl.util.spvc.Spv.SpvOpConvertUToF;
import static org.lwjgl.util.spvc.Spv.SpvOpExtInst;
import static org.lwjgl.util.spvc.Spv.SpvOpFAdd;
import static org.lwjgl.util.spvc.Spv.SpvOpFDiv;
import static org.lwjgl.util.spvc.Spv.SpvOpFMul;
import static org.lwjgl.util.spvc.Spv.SpvOpFNegate;
import static org.lwjgl.util.spvc.Spv.SpvOpFOrdLessThan;
import static org.lwjgl.util.spvc.Spv.SpvOpFOrdLessThanEqual;
import static org.lwjgl.util.spvc.Spv.SpvOpFunction;
import static org.lwjgl.util.spvc.Spv.SpvOpFunctionCall;
import static org.lwjgl.util.spvc.Spv.SpvOpFunctionEnd;
import static org.lwjgl.util.spvc.Spv.SpvOpIAdd;
import static org.lwjgl.util.spvc.Spv.SpvOpIEqual;
import static org.lwjgl.util.spvc.Spv.SpvOpINotEqual;
import static org.lwjgl.util.spvc.Spv.SpvOpISub;
import static org.lwjgl.util.spvc.Spv.SpvOpImageFetch;
import static org.lwjgl.util.spvc.Spv.SpvOpLabel;
import static org.lwjgl.util.spvc.Spv.SpvOpLoad;
import static org.lwjgl.util.spvc.Spv.SpvOpLogicalOr;
import static org.lwjgl.util.spvc.Spv.SpvOpPhi;
import static org.lwjgl.util.spvc.Spv.SpvOpReturn;
import static org.lwjgl.util.spvc.Spv.SpvOpSelect;
import static org.lwjgl.util.spvc.Spv.SpvOpSelectionMerge;
import static org.lwjgl.util.spvc.Spv.SpvOpShiftLeftLogical;
import static org.lwjgl.util.spvc.Spv.SpvOpShiftRightLogical;
import static org.lwjgl.util.spvc.Spv.SpvOpStore;
import static org.lwjgl.util.spvc.Spv.SpvOpTypeArray;
import static org.lwjgl.util.spvc.Spv.SpvOpTypeBool;
import static org.lwjgl.util.spvc.Spv.SpvOpTypeFloat;
import static org.lwjgl.util.spvc.Spv.SpvOpTypeFunction;
import static org.lwjgl.util.spvc.Spv.SpvOpTypeImage;
import static org.lwjgl.util.spvc.Spv.SpvOpTypeInt;
import static org.lwjgl.util.spvc.Spv.SpvOpTypeStruct;
import static org.lwjgl.util.spvc.Spv.SpvOpTypeVector;
import static org.lwjgl.util.spvc.Spv.SpvOpTypeVoid;
import static org.lwjgl.util.spvc.Spv.SpvOpUGreaterThan;
import static org.lwjgl.util.spvc.Spv.SpvOpUGreaterThanEqual;
import static org.lwjgl.util.spvc.Spv.SpvStorageClassInput;
import static org.lwjgl.util.spvc.Spv.SpvStorageClassOutput;
import static org.lwjgl.util.spvc.Spv.SpvStorageClassUniform;
import static org.lwjgl.util.spvc.Spv.SpvStorageClassUniformConstant;

import dev.luciora.client.renderpearl.spirv.SpirvModule.Inst;
import java.util.ArrayList;
import java.util.List;

final class EntryPointWrapper {
    final SpirvModule m;
    final List<Inst> body = new ArrayList<>();
    final int uint, sint, fp, bool;
    private final int original, wrapper, voidType;
    private int params;

    EntryPointWrapper(SpirvModule module, String entry) {
        m = module;
        uint = m.uint();
        sint = m.type(SpvOpTypeInt, 32, 1);
        fp = m.type(SpvOpTypeFloat, 32);
        bool = m.type(SpvOpTypeBool);
        original = m.entryId();
        wrapper = m.id();
        voidType = m.type(SpvOpTypeVoid);
        int signature = m.type(SpvOpTypeFunction, voidType);
        m.name(original, "lc_user_main");
        m.name(wrapper, entry);
        m.entry(wrapper, entry);
        var function = new Inst(SpvOpFunction, voidType, wrapper, 0, signature);
        body.add(function);
        body.add(new Inst(SpvOpLabel, m.id()));
    }

    int op(int opcode, int type, int... args) {
        return m.emit(body, opcode, type, args);
    }
    int u(int value) {
        return m.u32(value);
    }
    int f(float value) {
        return m.constant(fp, Float.floatToRawIntBits(value));
    }
    int load(int variable) {
        return op(SpvOpLoad, m.pointee(variable), variable);
    }
    void store(int variable, int value) {
        body.add(new Inst(SpvOpStore, variable, value));
    }
    int uniform(String name, int set, int binding, int vectors) {
        int words = m.type(SpvOpTypeArray, m.type(SpvOpTypeVector, uint, 4), u(vectors));
        m.decorate(words, SpvDecorationArrayStride, 16);
        int block = m.type(SpvOpTypeStruct, words);
        m.name(block, name);
        m.memberName(block, 0, "raw");
        m.decorate(block, SpvDecorationBlock);
        m.memberDecorate(block, 0, SpvDecorationOffset, 0);
        int id = m.variable(SpvStorageClassUniform, block);
        m.name(id, name + "Instance");
        ResourceBindingRewriter.binding(m, id, set, binding);
        return id;
    }
    int uniformWord(int block, int i) {
        return op(SpvOpLoad, uint, op(SpvOpAccessChain, m.pointer(SpvStorageClassUniform, uint), block, u(0), u(i / 4), u(i % 4)));
    }
    int param(int i) {
        if (params == 0)
            params = uniform("LcDrawParams", 3, 1, 6);
        return uniformWord(params, i);
    }
    int input(int builtin, int type) {
        int id = m.variable(SpvStorageClassInput, type);
        m.decorate(id, SpvDecorationBuiltIn, builtin);
        return id;
    }
    static int builtin(SpirvModule m, int storage, int builtin) {
        return m.globals(storage).stream().filter(id -> m.decoration(id, -1, SpvDecorationBuiltIn, -1) == builtin).findFirst().orElse(0);
    }
    int privatizeInput(int id, int type) {
        int builtin = m.decoration(id, -1, SpvDecorationBuiltIn, -1);
        int location = m.decoration(id, -1, SpvDecorationLocation, -1);
        DeadVaryingPruner.privatize(m, id);
        int replacement = m.variable(SpvStorageClassInput, type);
        if (builtin >= 0)
            m.decorate(replacement, SpvDecorationBuiltIn, builtin);
        else
            m.decorate(replacement, SpvDecorationLocation, location);
        return replacement;
    }
    void drawBase(int id, int word) {
        if (id == 0)
            return;
        int type = m.pointee(id), hw = privatizeInput(id, type);
        store(id, op(SpvOpIAdd, type, load(hw), op(SpvOpBitcast, type, param(word))));
    }
    void call() {
        op(SpvOpFunctionCall, voidType, original);
    }
    void decodeDisplayOutput() {
        final int glslPow = 26;
        for (int output : m.globals(SpvStorageClassOutput)) {
            if (m.decoration(output, -1, SpvDecorationLocation, -1) != 0)
                continue;
            var type = m.def(m.pointee(output));
            if (type.op() != SpvOpTypeVector || type.get(1) != fp || type.get(2) < 3)
                continue;
            for (int channel = 0; channel < 3; ++channel) {
                int ptr = op(SpvOpAccessChain, m.pointer(SpvStorageClassOutput, fp), output, u(channel));
                int value = op(SpvOpLoad, fp, ptr);
                int toe = op(SpvOpFDiv, fp, value, f(12.92f));
                int base = op(SpvOpFDiv, fp, op(SpvOpFAdd, fp, value, f(0.055f)), f(1.055f));
                int positive = op(SpvOpSelect, fp, op(SpvOpFOrdLessThan, bool, base, f(0)), f(0), base);
                int curve = op(SpvOpExtInst, fp, m.glsl(), glslPow, positive, f(2.4f));
                store(ptr, op(SpvOpSelect, fp, op(SpvOpFOrdLessThanEqual, bool, value, f(0.04045f)), toe, curve));
            }
        }
    }
    void finish(boolean flip) {
        if (flip) {
            int position = builtin(m, SpvStorageClassOutput, SpvBuiltInPosition);
            if (position != 0) {
                int y = op(SpvOpAccessChain, m.pointer(SpvStorageClassOutput, fp), position, u(1));
                store(y, op(SpvOpFNegate, fp, op(SpvOpLoad, fp, y)));
            }
        }
        body.add(new Inst(SpvOpReturn));
        body.add(new Inst(SpvOpFunctionEnd));
        m.code.addAll(body);
    }
    void resident(int vertex, int instance, int visibility, boolean dx) {
        if (visibility != 0) {
            int start = load(privatizeInput(visibility, uint));
            int frame = uniform("LcTerrainFrame", 0, 0, 14);
            int now = uniformWord(frame, 52), duration = uniformWord(frame, 53);
            int elapsed = op(SpvOpSelect, uint, op(SpvOpUGreaterThan, bool, now, start), op(SpvOpISub, uint, now, start), u(0));
            int done = op(SpvOpLogicalOr, bool, op(SpvOpIEqual, bool, start, u(0)), op(SpvOpIEqual, bool, now, u(0)));
            done = op(SpvOpLogicalOr, bool, done, op(SpvOpUGreaterThanEqual, bool, elapsed, duration));
            int fraction = op(SpvOpFMul, fp, op(SpvOpConvertUToF, fp, elapsed), op(SpvOpBitcast, fp, uniformWord(frame, 54)));
            store(visibility, op(SpvOpSelect, fp, done, f(1), op(SpvOpSelect, fp, op(SpvOpFOrdLessThan, bool, fraction, f(1)), fraction, f(1))));
        }
        if (vertex == 0 && instance == 0)
            return;
        int v4 = m.type(SpvOpTypeVector, uint, 4);
        int input = m.variable(SpvStorageClassInput, v4);
        m.decorate(input, SpvDecorationLocation, 6);
        int ids = load(input);
        if (instance != 0) {
            DeadVaryingPruner.privatize(m, instance);
            store(instance, op(SpvOpBitcast, m.pointee(instance), op(SpvOpCompositeExtract, uint, ids, 0)));
        }
        if (vertex == 0)
            return;
        int hw = load(privatizeInput(vertex, m.pointee(vertex)));
        int physical = op(SpvOpBitcast, uint, hw);
        if (!dx)
            physical = op(SpvOpISub, uint, physical, op(SpvOpCompositeExtract, uint, ids, 2));
        int quad = op(SpvOpShiftRightLogical, uint, physical, u(2));
        int offset = op(SpvOpCompositeExtract, uint, ids, 3);
        int image = m.type(SpvOpTypeImage, uint, SpvDimBuffer, 0, 0, 0, 1, SpvImageFormatR32ui);
        m.capability(SpvCapabilitySampledBuffer);
        int quads = m.variable(SpvStorageClassUniformConstant, image);
        m.name(quads, "LcOriginalQuads");
        ResourceBindingRewriter.binding(m, quads, 0, 1);
        int check = m.id(), merge = m.id(), skip = m.id();
        int hasMapping = op(SpvOpINotEqual, bool, offset, u(-1));
        body.add(new Inst(SpvOpSelectionMerge, merge, 0));
        body.add(new Inst(SpvOpBranchConditional, hasMapping, check, skip));
        body.add(new Inst(SpvOpLabel, check));
        int mapped = op(SpvOpCompositeExtract, uint, op(SpvOpImageFetch, v4, load(quads), op(SpvOpIAdd, uint, offset, quad)), 0);
        body.add(new Inst(SpvOpBranch, merge));
        body.add(new Inst(SpvOpLabel, skip));
        body.add(new Inst(SpvOpBranch, merge));
        body.add(new Inst(SpvOpLabel, merge));
        quad = op(SpvOpPhi, uint, mapped, check, quad, skip);
        int low = op(SpvOpBitwiseAnd, uint, physical, u(3));
        int logical =
            op(SpvOpIAdd, uint, op(SpvOpCompositeExtract, uint, ids, 1), op(SpvOpIAdd, uint, op(SpvOpShiftLeftLogical, uint, quad, u(2)), low));
        store(vertex, op(SpvOpBitcast, m.pointee(vertex), logical));
    }
}
