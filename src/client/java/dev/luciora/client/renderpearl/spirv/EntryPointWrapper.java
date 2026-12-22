package dev.luciora.client.renderpearl.spirv;

import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvBuiltInPosition;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvCapabilitySampledBuffer;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationArrayStride;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationBlock;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationBuiltIn;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationLocation;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDecorationOffset;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvDimBuffer;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvImageFormatR32ui;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpAccessChain;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpBitcast;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpBitwiseAnd;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpBranch;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpBranchConditional;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpCompositeExtract;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpConvertUToF;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFMul;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFNegate;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFOrdLessThan;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFunction;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFunctionCall;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpFunctionEnd;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpIAdd;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpIEqual;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpINotEqual;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpISub;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpImageFetch;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpLabel;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpLoad;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpLogicalOr;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpPhi;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpReturn;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpSelect;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpSelectionMerge;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpShiftLeftLogical;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpShiftRightLogical;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpStore;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeArray;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeBool;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeFloat;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeFunction;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeImage;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeInt;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeStruct;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeVector;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpTypeVoid;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpUGreaterThan;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvOpUGreaterThanEqual;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassInput;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassOutput;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassUniform;
import static dev.luciora.client.renderpearl.spirv.SpirvConstants.SpvStorageClassUniformConstant;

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
        m.name(original, "luciora_gpu_user_main");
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
            int frame = uniform("LcTerrainParams", 2, 63, 2);
            int now = uniformWord(frame, 4), duration = uniformWord(frame, 5);
            int elapsed = op(SpvOpSelect, uint, op(SpvOpUGreaterThan, bool, now, start), op(SpvOpISub, uint, now, start), u(0));
            int done = op(SpvOpLogicalOr, bool, op(SpvOpIEqual, bool, start, u(0)), op(SpvOpIEqual, bool, now, u(0)));
            done = op(SpvOpLogicalOr, bool, done, op(SpvOpUGreaterThanEqual, bool, elapsed, duration));
            int fraction = op(SpvOpFMul, fp, op(SpvOpConvertUToF, fp, elapsed), op(SpvOpBitcast, fp, uniformWord(frame, 6)));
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
